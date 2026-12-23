#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"

#include <simple/simple_order_book.h>

#include <deque>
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

struct TrackedOrder final : public liquibook::simple::SimpleOrder {
  TrackedOrder(std::string id,
               uint64_t seq,
               OrderSide s,
               int64_t px,
               int64_t qty)
      : SimpleOrder(s == OrderSide::Buy,
                    static_cast<liquibook::book::Price>(px),
                    static_cast<liquibook::book::Quantity>(qty)),
        order_id(std::move(id)),
        biz_seq(seq),
        side(s),
        initial_qty(qty) {}

  std::string order_id;
  uint64_t biz_seq{0};
  OrderSide side{OrderSide::None};
  int64_t initial_qty{0};
  int64_t cancelled_qty{0};
  bool ever_accepted{false};
  bool ever_cancelled{false};
  bool ever_rejected{false};
};

} // namespace

struct LiquibookAdapter::Impl {
  class ObservingOrderBook final : public liquibook::simple::SimpleOrderBook<> {
  public:
    explicit ObservingOrderBook(Impl* owner) : owner_(owner) {}

    void perform_callback(SimpleCallback& cb) override {
      liquibook::simple::SimpleOrderBook<>::perform_callback(cb);
      owner_->OnBookCallback(cb);
    }

  private:
    Impl* owner_;
  };

  explicit Impl(std::string profile)
      : fault_profile(std::move(profile)), book(this) {}

  void OnBookCallback(ObservingOrderBook::SimpleCallback& cb) {
    using Cb = ObservingOrderBook::SimpleCallback;
    switch (cb.type) {
      case Cb::cb_order_accept: {
        if (auto it = order_by_ptr.find(cb.order); it != order_by_ptr.end()) {
          it->second->ever_accepted = true;
        }
        // Phase 1 contract: NewLimit acceptance is signified by CommandEndMarker(Completed),
        // without emitting TraceEvent::OrderAccepted.
        break;
      }
      case Cb::cb_order_fill: {
        auto taker_it = order_by_ptr.find(cb.order);
        auto maker_it = order_by_ptr.find(cb.matched_order);
        if (taker_it != order_by_ptr.end() && maker_it != order_by_ptr.end()) {
          TraceEvent ev;
          ev.run_side = current_run_side;
          ev.input_pos = current_input_pos;
          ev.output_ordinal = next_output_ordinal++;
          ev.biz_seq = current_biz_seq;
          ev.event_kind = TraceEventKind::Trade;
          ev.subject_order_id = taker_it->second->order_id;
          ev.counterparty_order_id = maker_it->second->order_id;
          ev.price_ticks = static_cast<int64_t>(cb.price);
          ev.qty_lots = static_cast<int64_t>(cb.quantity);
          current_events.push_back(std::move(ev));
        }
        break;
      }
      case Cb::cb_order_cancel: {
        auto it = order_by_ptr.find(cb.order);
        if (it != order_by_ptr.end()) {
          TrackedOrder* tracked = it->second;
          const int64_t cancelled_qty =
              cb.quantity > 0 ? static_cast<int64_t>(cb.quantity) : pre_cancel_open_qty;
          tracked->ever_cancelled = true;
          tracked->cancelled_qty += cancelled_qty;

          TraceEvent ev;
          ev.run_side = current_run_side;
          ev.input_pos = current_input_pos;
          ev.output_ordinal = next_output_ordinal++;
          ev.biz_seq = current_biz_seq;
          ev.event_kind = TraceEventKind::OrderCancelled;
          ev.subject_order_id = tracked->order_id;
          ev.price_ticks = static_cast<int64_t>(tracked->price());
          ev.qty_lots = cancelled_qty;
          current_events.push_back(std::move(ev));
        }
        break;
      }
      case Cb::cb_order_reject: {
        current_step_rejected = true;
        TraceEvent ev;
        ev.run_side = current_run_side;
        ev.input_pos = current_input_pos;
        ev.output_ordinal = next_output_ordinal++;
        ev.biz_seq = current_biz_seq;
        ev.event_kind = TraceEventKind::OrderRejected;
        if (auto it = order_by_ptr.find(cb.order); it != order_by_ptr.end()) {
          it->second->ever_rejected = true;
          ev.subject_order_id = it->second->order_id;
          ev.price_ticks = static_cast<int64_t>(it->second->price());
          ev.qty_lots = it->second->initial_qty;
        }
        ev.detail = (cb.reject_reason != nullptr) ? cb.reject_reason : "order rejected";
        current_events.push_back(std::move(ev));
        break;
      }
      case Cb::cb_order_cancel_reject: {
        current_step_rejected = true;
        TraceEvent ev;
        ev.run_side = current_run_side;
        ev.input_pos = current_input_pos;
        ev.output_ordinal = next_output_ordinal++;
        ev.biz_seq = current_biz_seq;
        ev.event_kind = TraceEventKind::OrderRejected;
        if (auto it = order_by_ptr.find(cb.order); it != order_by_ptr.end()) {
          ev.subject_order_id = it->second->order_id;
        }
        ev.detail = (cb.reject_reason != nullptr) ? cb.reject_reason : "cancel rejected";
        current_events.push_back(std::move(ev));
        break;
      }
      default:
        break;
    }
  }

  template <typename TrackerMap>
  void CollectSideLevels(const TrackerMap& side_map,
                         bool collect_levels,
                         int64_t& total_qty,
                         std::vector<PriceLevelSnapshot>& out_levels) const {
    for (const auto& [key, tracker] : side_map) {
      const int64_t qty = static_cast<int64_t>(tracker.open_qty());
      if (qty <= 0) {
        continue;
      }
      total_qty += qty;
      if (!collect_levels) {
        continue;
      }
      const auto ptr_it = order_by_ptr.find(tracker.ptr());
      if (ptr_it == order_by_ptr.end()) {
        continue;
      }
      const TrackedOrder* tracked = ptr_it->second;
      const int64_t price_ticks = static_cast<int64_t>(key.price());
      if (out_levels.empty() || out_levels.back().price_ticks != price_ticks) {
        PriceLevelSnapshot lvl;
        lvl.price_ticks = price_ticks;
        out_levels.push_back(std::move(lvl));
      }
      PriceLevelSnapshot& lvl = out_levels.back();
      lvl.total_qty += qty;
      lvl.orders.push_back(RestingOrderEntry{tracked->order_id, tracked->biz_seq, qty});
    }
  }

  std::string fault_profile;
  // orders_ must outlive book_ so SimpleOrder* pointers remain valid until book_ destructs.
  std::deque<TrackedOrder> orders;
  std::unordered_map<std::string, TrackedOrder*> order_by_id;
  std::unordered_map<const liquibook::simple::SimpleOrder*, TrackedOrder*> order_by_ptr;
  ObservingOrderBook book;

  // Per-command transient state
  RunSide current_run_side{RunSide::Baseline};
  uint64_t current_input_pos{0};
  uint64_t current_biz_seq{0};
  uint32_t next_output_ordinal{0};
  int64_t pre_cancel_open_qty{0};
  bool current_step_rejected{false};
  std::vector<TraceEvent> current_events;
};

LiquibookAdapter::LiquibookAdapter(std::string fault_profile)
    : impl_(std::make_unique<Impl>(std::move(fault_profile))) {}

LiquibookAdapter::~LiquibookAdapter() = default;
LiquibookAdapter::LiquibookAdapter(LiquibookAdapter&&) noexcept = default;
LiquibookAdapter& LiquibookAdapter::operator=(LiquibookAdapter&&) noexcept = default;

std::string LiquibookAdapter::EngineId() const {
  return "liquibook_v2";
}

OrderBookStepResult LiquibookAdapter::ApplyCommand(const OrderCommand& cmd, RunSide run_side) {
  OrderBookStepResult result;

  impl_->current_run_side = run_side;
  impl_->current_input_pos = cmd.input_pos;
  impl_->current_biz_seq = cmd.biz_seq;
  impl_->next_output_ordinal = 0;
  impl_->pre_cancel_open_qty = 0;
  impl_->current_step_rejected = false;
  impl_->current_events.clear();

  auto emit_local_reject = [&](const std::string& reason) {
    TraceEvent ev;
    ev.run_side = run_side;
    ev.input_pos = cmd.input_pos;
    ev.output_ordinal = impl_->next_output_ordinal++;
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
      emit_local_reject("empty order_id");
      return result;
    }
    if (impl_->order_by_id.find(cmd.order_id) != impl_->order_by_id.end()) {
      emit_local_reject("duplicate order_id");
      return result;
    }
    if (cmd.side != OrderSide::Buy && cmd.side != OrderSide::Sell) {
      emit_local_reject("invalid NewLimit side");
      return result;
    }
    if (cmd.price_ticks < 1 || cmd.price_ticks > kMaxSafePrice) {
      emit_local_reject("price_ticks out of safe bounds");
      return result;
    }
    if (cmd.qty_lots < 1 || cmd.qty_lots > kMaxSafeQty) {
      emit_local_reject("qty_lots out of safe bounds");
      return result;
    }

    TrackedOrder& tracked = impl_->orders.emplace_back(
        cmd.order_id, cmd.biz_seq, cmd.side, cmd.price_ticks, cmd.qty_lots);
    liquibook::simple::SimpleOrder* ptr = &tracked;
    impl_->order_by_id.emplace(tracked.order_id, &tracked);
    impl_->order_by_ptr.emplace(ptr, &tracked);

    impl_->book.add(ptr);

    result.end_status = impl_->current_step_rejected
                            ? CommandEndStatus::Rejected
                            : CommandEndStatus::Completed;
    result.events = std::move(impl_->current_events);
    return result;
  }

  if (cmd.cmd_type == CommandType::Cancel) {
    if (cmd.qty_lots != 0) {
      emit_local_reject("partial cancel is unsupported in Phase 1");
      return result;
    }
    auto it = impl_->order_by_id.find(cmd.order_id);
    if (it == impl_->order_by_id.end()) {
      emit_local_reject("cancel target order not found");
      return result;
    }
    TrackedOrder* tracked = it->second;
    if (tracked->ever_rejected) {
      emit_local_reject("cancel target order was rejected");
      return result;
    }

    impl_->pre_cancel_open_qty = static_cast<int64_t>(tracked->open_qty());
    impl_->book.cancel(tracked);

    result.end_status = impl_->current_step_rejected
                            ? CommandEndStatus::Rejected
                            : CommandEndStatus::Completed;
    result.events = std::move(impl_->current_events);
    return result;
  }

  emit_local_reject("unsupported command type in Phase 1");
  return result;
}

StateSample LiquibookAdapter::CaptureStateSample(SamplePoint point,
                                                  uint64_t after_input_pos,
                                                  VisibilityScope requested_scope) const {
  StateSample sample;
  sample.sample_point = point;
  sample.after_input_pos = after_input_pos;
  sample.visibility_scope = requested_scope;

  const bool collect_levels = (requested_scope == VisibilityScope::FullQueueOrder);
  impl_->CollectSideLevels(
      impl_->book.bids(), collect_levels, sample.total_bid_qty, sample.bid_queue_levels);
  impl_->CollectSideLevels(
      impl_->book.asks(), collect_levels, sample.total_ask_qty, sample.ask_queue_levels);

  const bool fault_trust_raw = (impl_->fault_profile == "trust-raw-open-qty-after-cancel");
  for (const auto& order : impl_->orders) {
    const int64_t raw_open =
        order.ever_rejected ? 0 : static_cast<int64_t>(order.open_qty());

    int64_t reported_active = 0;
    if (fault_trust_raw) {
      reported_active = raw_open;
    } else {
      const auto st = order.state();
      if (order.ever_rejected ||
          st == liquibook::simple::os_cancelled ||
          st == liquibook::simple::os_complete ||
          st == liquibook::simple::os_rejected) {
        reported_active = 0;
      } else {
        reported_active = raw_open;
      }
    }

    sample.raw_open_qty_by_order.emplace(order.order_id, raw_open);
    sample.reported_active_qty_by_order.emplace(order.order_id, reported_active);
  }

  return sample;
}

} // namespace replaydelta::adapters::orderbook
