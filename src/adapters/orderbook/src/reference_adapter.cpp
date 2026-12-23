#include "replaydelta/adapters/orderbook/reference_adapter.hpp"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replaydelta::adapters::orderbook {

namespace {

using replaydelta::core::CommandEndStatus;
using replaydelta::core::CommandType;
using replaydelta::core::kMaxSafePrice;
using replaydelta::core::kMaxSafeQty;
using replaydelta::core::OrderBookStepResult;
using replaydelta::core::OrderCommand;
using replaydelta::core::OrderSide;
using replaydelta::core::PriceLevelSnapshot;
using replaydelta::core::RestingOrderEntry;
using replaydelta::core::RunSide;
using replaydelta::core::SamplePoint;
using replaydelta::core::StateSample;
using replaydelta::core::TraceEvent;
using replaydelta::core::TraceEventKind;
using replaydelta::core::VisibilityScope;

struct RefOrder {
  std::string order_id;
  uint64_t biz_seq{0};
  OrderSide side{OrderSide::None};
  int64_t price_ticks{0};
  int64_t initial_qty{0};
  int64_t filled_qty{0};
  int64_t cancelled_qty{0};
  bool rejected{false};
  bool cancelled{false};

  int64_t open_qty() const {
    return filled_qty < initial_qty ? (initial_qty - filled_qty) : 0;
  }

  int64_t active_qty() const {
    return (rejected || cancelled) ? 0 : open_qty();
  }
};

template <typename BookMap>
void collect_side_levels(const BookMap& book,
                         bool collect_levels,
                         int64_t& total_qty,
                         std::vector<PriceLevelSnapshot>& out_levels) {
  for (const auto& [price, queue] : book) {
    PriceLevelSnapshot lvl;
    lvl.price_ticks = price;
    for (const RefOrder* order : queue) {
      const int64_t qty = order->active_qty();
      if (qty <= 0) {
        continue;
      }
      total_qty += qty;
      if (collect_levels) {
        lvl.total_qty += qty;
        lvl.orders.push_back(RestingOrderEntry{order->order_id, order->biz_seq, qty});
      }
    }
    if (collect_levels && !lvl.orders.empty()) {
      out_levels.push_back(std::move(lvl));
    }
  }
}

} // namespace

struct ReferenceBookAdapter::Impl {
  explicit Impl(std::string profile) : fault_profile(std::move(profile)) {}

  std::string fault_profile;
  bool swap_first_two_buyers_triggered{false};
  std::deque<RefOrder> orders;
  std::unordered_map<std::string, RefOrder*> order_by_id;
  std::map<int64_t, std::vector<RefOrder*>, std::greater<int64_t>> bids;
  std::map<int64_t, std::vector<RefOrder*>, std::less<int64_t>> asks;
};

ReferenceBookAdapter::ReferenceBookAdapter(std::string fault_profile)
    : impl_(std::make_unique<Impl>(std::move(fault_profile))) {}

ReferenceBookAdapter::~ReferenceBookAdapter() = default;
ReferenceBookAdapter::ReferenceBookAdapter(ReferenceBookAdapter&&) noexcept = default;
ReferenceBookAdapter& ReferenceBookAdapter::operator=(ReferenceBookAdapter&&) noexcept = default;

std::string ReferenceBookAdapter::EngineId() const {
  return "reference_book";
}

OrderBookStepResult ReferenceBookAdapter::ApplyCommand(const OrderCommand& cmd, RunSide run_side) {
  OrderBookStepResult result;
  uint32_t next_ordinal = 0;

  auto emit_reject = [&](const std::string& reason) {
    TraceEvent ev;
    ev.run_side = run_side;
    ev.input_pos = cmd.input_pos;
    ev.output_ordinal = next_ordinal++;
    ev.biz_seq = cmd.biz_seq;
    ev.event_kind = TraceEventKind::OrderRejected;
    ev.subject_order_id = cmd.order_id;
    ev.price_ticks = cmd.price_ticks;
    ev.qty_lots = cmd.qty_lots;
    ev.detail = reason;
    result.end_status = CommandEndStatus::Rejected;
    result.events.push_back(std::move(ev));
    result.diagnostic = reason;
  };

  if (cmd.cmd_type == CommandType::NewLimit) {
    if (cmd.order_id.empty()) {
      emit_reject("empty order_id");
      return result;
    }
    if (impl_->order_by_id.find(cmd.order_id) != impl_->order_by_id.end()) {
      emit_reject("duplicate order_id");
      return result;
    }
    if (cmd.side != OrderSide::Buy && cmd.side != OrderSide::Sell) {
      emit_reject("invalid NewLimit side");
      return result;
    }
    if (cmd.price_ticks < 1 || cmd.price_ticks > kMaxSafePrice) {
      emit_reject("price_ticks out of safe bounds");
      return result;
    }
    if (cmd.qty_lots < 1 || cmd.qty_lots > kMaxSafeQty) {
      emit_reject("qty_lots out of safe bounds");
      return result;
    }

    RefOrder& taker = impl_->orders.emplace_back();
    taker.order_id = cmd.order_id;
    taker.biz_seq = cmd.biz_seq;
    taker.side = cmd.side;
    taker.price_ticks = cmd.price_ticks;
    taker.initial_qty = cmd.qty_lots;
    impl_->order_by_id.emplace(taker.order_id, &taker);

    if (taker.side == OrderSide::Buy) {
      while (taker.open_qty() > 0 && !impl_->asks.empty()) {
        auto best_it = impl_->asks.begin();
        if (taker.price_ticks < best_it->first) {
          break;
        }
        auto& level = best_it->second;
        if (level.empty()) {
          impl_->asks.erase(best_it);
          continue;
        }
        RefOrder* maker = level.front();
        const int64_t fill_qty = std::min(taker.open_qty(), maker->open_qty());
        taker.filled_qty += fill_qty;
        maker->filled_qty += fill_qty;

        TraceEvent ev;
        ev.run_side = run_side;
        ev.input_pos = cmd.input_pos;
        ev.output_ordinal = next_ordinal++;
        ev.biz_seq = cmd.biz_seq;
        ev.event_kind = TraceEventKind::Trade;
        ev.subject_order_id = taker.order_id;
        ev.counterparty_order_id = maker->order_id;
        ev.price_ticks = maker->price_ticks;
        ev.qty_lots = fill_qty;
        result.events.push_back(std::move(ev));

        if (maker->open_qty() == 0) {
          level.erase(level.begin());
        }
        if (level.empty()) {
          impl_->asks.erase(best_it);
        }
      }
      if (taker.open_qty() > 0) {
        impl_->bids[taker.price_ticks].push_back(&taker);
      }
    } else {
      while (taker.open_qty() > 0 && !impl_->bids.empty()) {
        auto best_it = impl_->bids.begin();
        if (taker.price_ticks > best_it->first) {
          break;
        }
        auto& level = best_it->second;
        if (level.empty()) {
          impl_->bids.erase(best_it);
          continue;
        }

        size_t match_idx = 0;
        if (impl_->fault_profile == "swap-first-two-buyers" &&
            !impl_->swap_first_two_buyers_triggered &&
            level.size() >= 2) {
          match_idx = 1;
          impl_->swap_first_two_buyers_triggered = true;
        }

        RefOrder* maker = level[match_idx];
        const int64_t fill_qty = std::min(taker.open_qty(), maker->open_qty());
        taker.filled_qty += fill_qty;
        maker->filled_qty += fill_qty;

        TraceEvent ev;
        ev.run_side = run_side;
        ev.input_pos = cmd.input_pos;
        ev.output_ordinal = next_ordinal++;
        ev.biz_seq = cmd.biz_seq;
        ev.event_kind = TraceEventKind::Trade;
        ev.subject_order_id = taker.order_id;
        ev.counterparty_order_id = maker->order_id;
        ev.price_ticks = maker->price_ticks;
        ev.qty_lots = fill_qty;
        result.events.push_back(std::move(ev));

        if (maker->open_qty() == 0) {
          level.erase(level.begin() + static_cast<std::ptrdiff_t>(match_idx));
        }
        if (level.empty()) {
          impl_->bids.erase(best_it);
        }
      }
      if (taker.open_qty() > 0) {
        impl_->asks[taker.price_ticks].push_back(&taker);
      }
    }

    result.end_status = CommandEndStatus::Completed;
    return result;
  }

  if (cmd.cmd_type == CommandType::Cancel) {
    if (cmd.qty_lots != 0) {
      emit_reject("partial cancel is unsupported in Phase 1");
      return result;
    }
    auto it = impl_->order_by_id.find(cmd.order_id);
    if (it == impl_->order_by_id.end()) {
      emit_reject("cancel target order not found");
      return result;
    }
    RefOrder* target = it->second;
    if (target->rejected || target->cancelled || target->open_qty() <= 0) {
      emit_reject("cancel target order is not active");
      return result;
    }

    const int64_t cancelled_qty = target->open_qty();
    target->cancelled = true;
    target->cancelled_qty += cancelled_qty;

    if (target->side == OrderSide::Buy) {
      auto lvl_it = impl_->bids.find(target->price_ticks);
      if (lvl_it != impl_->bids.end()) {
        auto& q = lvl_it->second;
        q.erase(std::remove(q.begin(), q.end(), target), q.end());
        if (q.empty()) {
          impl_->bids.erase(lvl_it);
        }
      }
    } else if (target->side == OrderSide::Sell) {
      auto lvl_it = impl_->asks.find(target->price_ticks);
      if (lvl_it != impl_->asks.end()) {
        auto& q = lvl_it->second;
        q.erase(std::remove(q.begin(), q.end(), target), q.end());
        if (q.empty()) {
          impl_->asks.erase(lvl_it);
        }
      }
    }

    TraceEvent ev;
    ev.run_side = run_side;
    ev.input_pos = cmd.input_pos;
    ev.output_ordinal = next_ordinal++;
    ev.biz_seq = cmd.biz_seq;
    ev.event_kind = TraceEventKind::OrderCancelled;
    ev.subject_order_id = target->order_id;
    ev.price_ticks = target->price_ticks;
    ev.qty_lots = cancelled_qty;
    result.events.push_back(std::move(ev));
    result.end_status = CommandEndStatus::Completed;
    return result;
  }

  emit_reject("unsupported command type in Phase 1");
  return result;
}

StateSample ReferenceBookAdapter::CaptureStateSample(SamplePoint point,
                                                     uint64_t after_input_pos,
                                                     VisibilityScope requested_scope) const {
  StateSample sample;
  sample.sample_point = point;
  sample.after_input_pos = after_input_pos;
  sample.visibility_scope = requested_scope;

  const bool collect_levels = (requested_scope == VisibilityScope::FullQueueOrder);
  collect_side_levels(impl_->bids, collect_levels, sample.total_bid_qty, sample.bid_queue_levels);
  collect_side_levels(impl_->asks, collect_levels, sample.total_ask_qty, sample.ask_queue_levels);

  const bool fault_trust_raw = (impl_->fault_profile == "trust-raw-open-qty-after-cancel");
  for (const auto& order : impl_->orders) {
    const int64_t raw_open = order.rejected ? 0 : order.open_qty();
    const int64_t reported_active =
        fault_trust_raw ? raw_open : (order.rejected ? 0 : order.active_qty());
    sample.raw_open_qty_by_order.emplace(order.order_id, raw_open);
    sample.reported_active_qty_by_order.emplace(order.order_id, reported_active);
  }

  return sample;
}

} // namespace replaydelta::adapters::orderbook
