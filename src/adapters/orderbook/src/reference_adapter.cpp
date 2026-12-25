#include "replaydelta/adapters/orderbook/reference_adapter.hpp"

#include "replaydelta/core/util/sha256.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <numeric>
#include <string>
#include <unordered_map>
#include <unordered_set>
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

bool compute_pro_rata_level_fills(const std::vector<RefOrder*>& active_level,
                                  int64_t level_fill_qty,
                                  const std::string& rounding_policy,
                                  const std::string& fault_profile,
                                  std::vector<int64_t>& out_fills,
                                  std::string& error_diagnostic) {
  out_fills.assign(active_level.size(), 0);
  if (active_level.empty() || level_fill_qty <= 0) {
    return true;
  }

  int64_t total_resting = 0;
  for (const RefOrder* o : active_level) {
    total_resting += o->active_qty();
  }
  if (total_resting <= 0) {
    return true;
  }

  // Full consumption of the entire level has no ambiguity regardless of policy.
  if (level_fill_qty >= total_resting) {
    for (size_t i = 0; i < active_level.size(); ++i) {
      out_fills[i] = active_level[i]->active_qty();
    }
    return true;
  }

  // Controlled counterexample fault: equal split across resting orders at this level.
  if (fault_profile == "pro-rata-equal-split") {
    int64_t remaining = level_fill_qty;
    const size_t n = active_level.size();
    const int64_t base = remaining / static_cast<int64_t>(n);
    for (size_t i = 0; i < n && remaining > 0; ++i) {
      const int64_t cap = active_level[i]->active_qty();
      const int64_t take = std::min({cap, base, remaining});
      out_fills[i] = take;
      remaining -= take;
    }
    for (size_t i = 0; i < n && remaining > 0; ++i) {
      const int64_t cap = active_level[i]->active_qty() - out_fills[i];
      if (cap > 0) {
        const int64_t take = std::min(cap, remaining);
        out_fills[i] += take;
        remaining -= take;
      }
    }
    return true;
  }

  // Compute exact floor shares and remainders using uint64_t to prevent signed overflow.
  const uint64_t u_total = static_cast<uint64_t>(total_resting);
  const uint64_t u_fill = static_cast<uint64_t>(level_fill_qty);
  std::vector<uint64_t> remainders(active_level.size(), 0);
  int64_t allocated = 0;
  bool any_remainder = false;

  for (size_t i = 0; i < active_level.size(); ++i) {
    const uint64_t u_rest = static_cast<uint64_t>(active_level[i]->active_qty());
    const uint64_t numer = u_fill * u_rest;
    const int64_t share = static_cast<int64_t>(numer / u_total);
    const uint64_t rem = numer % u_total;
    out_fills[i] = std::min(share, active_level[i]->active_qty());
    allocated += out_fills[i];
    remainders[i] = rem;
    if (rem != 0) {
      any_remainder = true;
    }
  }

  int64_t leftover = level_fill_qty - allocated;
  if (leftover == 0 && !any_remainder) {
    return true;
  }

  if (rounding_policy.empty()) {
    error_diagnostic =
        "RoundingPolicyRequired: pro_rata_by_resting_v1 encountered indivisible allocation "
        "(fill_qty=" + std::to_string(level_fill_qty) +
        ", total_resting=" + std::to_string(total_resting) +
        "); explicitly declare pro_rata_rounding_policy "
        "('floor_plus_fifo_remainder' or 'largest_remainder_fifo_tie')";
    return false;
  }

  if (rounding_policy == "floor_plus_fifo_remainder") {
    while (leftover > 0) {
      bool progressed = false;
      for (size_t i = 0; i < active_level.size() && leftover > 0; ++i) {
        if (out_fills[i] < active_level[i]->active_qty()) {
          ++out_fills[i];
          --leftover;
          progressed = true;
        }
      }
      if (!progressed) {
        break;
      }
    }
    return true;
  }

  if (rounding_policy == "largest_remainder_fifo_tie") {
    std::vector<size_t> indices(active_level.size());
    std::iota(indices.begin(), indices.end(), size_t{0});
    std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
      return remainders[a] > remainders[b];
    });
    while (leftover > 0) {
      bool progressed = false;
      for (size_t idx : indices) {
        if (leftover == 0) {
          break;
        }
        if (out_fills[idx] < active_level[idx]->active_qty()) {
          ++out_fills[idx];
          --leftover;
          progressed = true;
        }
      }
      if (!progressed) {
        break;
      }
    }
    return true;
  }

  error_diagnostic = "RoundingPolicyRequired: unknown pro_rata_rounding_policy '" + rounding_policy + "'";
  return false;
}

} // namespace

struct ReferenceBookAdapter::Impl {
  Impl(std::string profile, std::string rule, std::string rounding)
      : fault_profile(std::move(profile)),
        rule_version(std::move(rule)),
        pro_rata_rounding_policy(std::move(rounding)) {}

  std::string fault_profile;
  std::string rule_version;
  std::string pro_rata_rounding_policy;
  bool swap_first_two_buyers_triggered{false};
  std::deque<RefOrder> orders;
  std::unordered_map<std::string, RefOrder*> order_by_id;
  std::map<int64_t, std::vector<RefOrder*>, std::greater<int64_t>> bids;
  std::map<int64_t, std::vector<RefOrder*>, std::less<int64_t>> asks;
};

ReferenceBookAdapter::ReferenceBookAdapter(std::string fault_profile,
                                           std::string rule_version,
                                           std::string pro_rata_rounding_policy)
    : impl_(std::make_unique<Impl>(std::move(fault_profile),
                                   std::move(rule_version),
                                   std::move(pro_rata_rounding_policy))) {}

ReferenceBookAdapter::~ReferenceBookAdapter() = default;
ReferenceBookAdapter::ReferenceBookAdapter(ReferenceBookAdapter&&) noexcept = default;
ReferenceBookAdapter& ReferenceBookAdapter::operator=(ReferenceBookAdapter&&) noexcept = default;

std::string ReferenceBookAdapter::EngineId() const {
  return "reference_book";
}

const std::string& ReferenceBookAdapter::RuleVersion() const {
  return impl_->rule_version;
}

const std::string& ReferenceBookAdapter::ProRataRoundingPolicy() const {
  return impl_->pro_rata_rounding_policy;
}

void ReferenceBookAdapter::Reset() {
  impl_->swap_first_two_buyers_triggered = false;
  impl_->orders.clear();
  impl_->order_by_id.clear();
  impl_->bids.clear();
  impl_->asks.clear();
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

    const bool is_pro_rata = (impl_->rule_version == "pro_rata_by_resting_v1");

    // Pre-validate pro-rata rounding policy BEFORE mutating any resting book state
    // so an indivisible fill without explicit policy fails cleanly with zero side effects.
    if (is_pro_rata) {
      int64_t sim_open = cmd.qty_lots;
      if (cmd.side == OrderSide::Buy) {
        for (const auto& [lvl_price, queue] : impl_->asks) {
          if (sim_open <= 0 || cmd.price_ticks < lvl_price) {
            break;
          }
          std::vector<RefOrder*> active;
          int64_t total_resting = 0;
          for (RefOrder* o : queue) {
            if (o->active_qty() > 0) {
              active.push_back(o);
              total_resting += o->active_qty();
            }
          }
          if (active.empty()) {
            continue;
          }
          const int64_t take = std::min(sim_open, total_resting);
          std::vector<int64_t> fills;
          std::string diag;
          if (!compute_pro_rata_level_fills(
                  active, take, impl_->pro_rata_rounding_policy, impl_->fault_profile, fills, diag)) {
            result.end_status = CommandEndStatus::Aborted;
            result.diagnostic = std::move(diag);
            return result;
          }
          sim_open -= take;
        }
      } else {
        for (const auto& [lvl_price, queue] : impl_->bids) {
          if (sim_open <= 0 || cmd.price_ticks > lvl_price) {
            break;
          }
          std::vector<RefOrder*> active;
          int64_t total_resting = 0;
          for (RefOrder* o : queue) {
            if (o->active_qty() > 0) {
              active.push_back(o);
              total_resting += o->active_qty();
            }
          }
          if (active.empty()) {
            continue;
          }
          const int64_t take = std::min(sim_open, total_resting);
          std::vector<int64_t> fills;
          std::string diag;
          if (!compute_pro_rata_level_fills(
                  active, take, impl_->pro_rata_rounding_policy, impl_->fault_profile, fills, diag)) {
            result.end_status = CommandEndStatus::Aborted;
            result.diagnostic = std::move(diag);
            return result;
          }
          sim_open -= take;
        }
      }
    }

    RefOrder& taker = impl_->orders.emplace_back();
    taker.order_id = cmd.order_id;
    taker.biz_seq = cmd.biz_seq;
    taker.side = cmd.side;
    taker.price_ticks = cmd.price_ticks;
    taker.initial_qty = cmd.qty_lots;
    impl_->order_by_id.emplace(taker.order_id, &taker);

    auto match_level_pro_rata = [&](auto& book_map, auto price_crosses) {
      while (taker.open_qty() > 0 && !book_map.empty()) {
        auto best_it = book_map.begin();
        if (!price_crosses(taker.price_ticks, best_it->first)) {
          break;
        }
        auto& level = best_it->second;
        std::vector<RefOrder*> active;
        int64_t total_resting = 0;
        for (RefOrder* o : level) {
          if (o->active_qty() > 0) {
            active.push_back(o);
            total_resting += o->active_qty();
          }
        }
        if (active.empty()) {
          book_map.erase(best_it);
          continue;
        }
        const int64_t level_take = std::min(taker.open_qty(), total_resting);
        std::vector<int64_t> fills;
        std::string diag;
        (void)compute_pro_rata_level_fills(
            active, level_take, impl_->pro_rata_rounding_policy, impl_->fault_profile, fills, diag);

        for (size_t i = 0; i < active.size(); ++i) {
          const int64_t fill_qty = fills[i];
          if (fill_qty <= 0) {
            continue;
          }
          RefOrder* maker = active[i];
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
        }

        level.erase(std::remove_if(level.begin(), level.end(), [](const RefOrder* o) {
                      return o->active_qty() <= 0;
                    }),
                    level.end());
        if (level.empty()) {
          book_map.erase(best_it);
        }
      }
    };

    if (taker.side == OrderSide::Buy) {
      if (is_pro_rata) {
        match_level_pro_rata(impl_->asks, [](int64_t taker_px, int64_t best_ask) {
          return taker_px >= best_ask;
        });
      } else {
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
      }
      if (taker.open_qty() > 0) {
        impl_->bids[taker.price_ticks].push_back(&taker);
      }
    } else {
      if (is_pro_rata) {
        match_level_pro_rata(impl_->bids, [](int64_t taker_px, int64_t best_bid) {
          return taker_px <= best_bid;
        });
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
      emit_reject("partial cancel is unsupported");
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

  emit_reject("unsupported command type");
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

std::string ReferenceBookAdapter::CaptureFullSnapshot(uint64_t at_seq) const {
  nlohmann::json orders_arr = nlohmann::json::array();
  for (const auto& o : impl_->orders) {
    orders_arr.push_back(nlohmann::json{
        {"order_id", o.order_id},
        {"biz_seq", o.biz_seq},
        {"side", std::string(replaydelta::core::to_string(o.side))},
        {"price_ticks", o.price_ticks},
        {"initial_qty", o.initial_qty},
        {"filled_qty", o.filled_qty},
        {"cancelled_qty", o.cancelled_qty},
        {"rejected", o.rejected},
        {"cancelled", o.cancelled}});
  }

  auto encode_book = [](const auto& book_map) {
    nlohmann::json levels = nlohmann::json::array();
    for (const auto& [price, queue] : book_map) {
      nlohmann::json ids = nlohmann::json::array();
      for (const RefOrder* o : queue) {
        if (o->active_qty() > 0) {
          ids.push_back(o->order_id);
        }
      }
      if (!ids.empty()) {
        levels.push_back(nlohmann::json{{"price_ticks", price}, {"order_ids", std::move(ids)}});
      }
    }
    return levels;
  };

  nlohmann::json snap{
      {"schema_version", std::string(kOrderBookSnapshotSchemaVersion)},
      {"at_seq", at_seq},
      {"rule_version", impl_->rule_version},
      {"pro_rata_rounding_policy", impl_->pro_rata_rounding_policy},
      {"orders", std::move(orders_arr)},
      {"bids", encode_book(impl_->bids)},
      {"asks", encode_book(impl_->asks)}};
  return snap.dump();
}

bool ReferenceBookAdapter::RestoreFullSnapshot(const std::string& state_blob,
                                               uint64_t& out_at_seq,
                                               std::string& error) {
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(state_blob);
  } catch (const std::exception& ex) {
    error = std::string("Invalid snapshot JSON: ") + ex.what();
    return false;
  }

  if (!j.is_object() ||
      !j.contains("schema_version") || !j["schema_version"].is_string() ||
      j["schema_version"].get<std::string>() != kOrderBookSnapshotSchemaVersion) {
    error = "Snapshot schema_version mismatch";
    return false;
  }
  if (!j.contains("at_seq") || !j["at_seq"].is_number_unsigned()) {
    error = "Snapshot missing unsigned at_seq";
    return false;
  }
  if (!j.contains("rule_version") || !j["rule_version"].is_string() ||
      j["rule_version"].get<std::string>() != impl_->rule_version) {
    error = "Snapshot rule_version does not match current adapter rule_version";
    return false;
  }
  if (j.contains("pro_rata_rounding_policy")) {
    if (!j["pro_rata_rounding_policy"].is_string() ||
        j["pro_rata_rounding_policy"].get<std::string>() != impl_->pro_rata_rounding_policy) {
      error = "Snapshot pro_rata_rounding_policy does not match current adapter policy";
      return false;
    }
  } else if (!impl_->pro_rata_rounding_policy.empty()) {
    error = "Snapshot missing pro_rata_rounding_policy required by current adapter";
    return false;
  }
  if (!j.contains("orders") || !j["orders"].is_array() ||
      !j.contains("bids") || !j["bids"].is_array() ||
      !j.contains("asks") || !j["asks"].is_array()) {
    error = "Snapshot missing orders/bids/asks arrays";
    return false;
  }

  std::deque<RefOrder> new_orders;
  std::unordered_map<std::string, RefOrder*> new_order_by_id;
  try {
    for (const auto& oj : j["orders"]) {
      if (!oj.is_object()) {
        error = "Snapshot order entry must be an object";
        return false;
      }
      RefOrder o;
      o.order_id = oj.at("order_id").get<std::string>();
      const auto& biz_j = oj.at("biz_seq");
      if (biz_j.is_number_unsigned()) {
        o.biz_seq = biz_j.get<uint64_t>();
      } else if (biz_j.is_number_integer() && biz_j.get<int64_t>() >= 0) {
        o.biz_seq = static_cast<uint64_t>(biz_j.get<int64_t>());
      } else {
        error = "Snapshot order has negative or non-integer biz_seq";
        return false;
      }
      const auto parsed_side = replaydelta::core::parse_order_side(oj.at("side").get<std::string>());
      if (!parsed_side.has_value()) {
        error = "Snapshot order has invalid side";
        return false;
      }
      o.side = *parsed_side;
      o.price_ticks = oj.at("price_ticks").get<int64_t>();
      o.initial_qty = oj.at("initial_qty").get<int64_t>();
      o.filled_qty = oj.at("filled_qty").get<int64_t>();
      o.cancelled_qty = oj.at("cancelled_qty").get<int64_t>();
      o.rejected = oj.at("rejected").get<bool>();
      o.cancelled = oj.at("cancelled").get<bool>();

      if (o.order_id.empty()) {
        error = "Snapshot order has empty order_id";
        return false;
      }
      if (o.price_ticks <= 0 || o.price_ticks > kMaxSafePrice) {
        error = "Snapshot order price_ticks out of safe bounds: " + o.order_id;
        return false;
      }
      if (o.initial_qty <= 0 || o.initial_qty > kMaxSafeQty) {
        error = "Snapshot order initial_qty out of safe bounds: " + o.order_id;
        return false;
      }
      if (o.filled_qty < 0 || o.cancelled_qty < 0 ||
          o.filled_qty > o.initial_qty ||
          o.cancelled_qty > (o.initial_qty - o.filled_qty)) {
        error = "Snapshot order accounting quantities out of bounds: " + o.order_id;
        return false;
      }
      if (o.rejected && (o.filled_qty != 0 || o.cancelled_qty != 0)) {
        error = "Snapshot rejected order has non-zero fills or cancels: " + o.order_id;
        return false;
      }

      if (new_order_by_id.find(o.order_id) != new_order_by_id.end()) {
        error = "Duplicate order_id in snapshot: " + o.order_id;
        return false;
      }
      RefOrder& stored = new_orders.emplace_back(std::move(o));
      new_order_by_id.emplace(stored.order_id, &stored);
    }

    std::unordered_set<std::string> queued_order_ids;
    auto decode_book = [&](const nlohmann::json& arr, auto& out_book, OrderSide expected_side) -> bool {
      for (const auto& lvl : arr) {
        const int64_t price = lvl.at("price_ticks").get<int64_t>();
        if (price <= 0 || price > kMaxSafePrice) {
          error = "Snapshot book level price_ticks out of bounds";
          return false;
        }
        if (out_book.find(price) != out_book.end()) {
          error = "Snapshot contains duplicate book price level: " + std::to_string(price);
          return false;
        }
        auto& vec = out_book[price];
        for (const auto& id_j : lvl.at("order_ids")) {
          const std::string oid = id_j.get<std::string>();
          auto it = new_order_by_id.find(oid);
          if (it == new_order_by_id.end()) {
            error = "Snapshot queue references unknown order_id: " + oid;
            return false;
          }
          if (!queued_order_ids.insert(oid).second) {
            error = "Snapshot queue contains duplicate order_id: " + oid;
            return false;
          }
          if (it->second->side != expected_side || it->second->price_ticks != price ||
              it->second->active_qty() <= 0) {
            error = "Snapshot queue order inconsistent with accounting: " + oid;
            return false;
          }
          vec.push_back(it->second);
        }
      }
      return true;
    };

    std::map<int64_t, std::vector<RefOrder*>, std::greater<int64_t>> new_bids;
    std::map<int64_t, std::vector<RefOrder*>, std::less<int64_t>> new_asks;
    if (!decode_book(j["bids"], new_bids, OrderSide::Buy) ||
        !decode_book(j["asks"], new_asks, OrderSide::Sell)) {
      return false;
    }

    for (const auto& o : new_orders) {
      if (o.active_qty() > 0 && queued_order_ids.count(o.order_id) == 0) {
        error = "Snapshot active order missing from resting book queues: " + o.order_id;
        return false;
      }
    }

    // Controlled fault injection for verifying snapshot queue-order corruption detection.
    if (impl_->fault_profile == "corrupt-snapshot-swap-first-two-buyers" && !new_bids.empty()) {
      auto& top_bids = new_bids.begin()->second;
      if (top_bids.size() >= 2) {
        std::swap(top_bids[0], top_bids[1]);
      }
    }

    const auto& at_seq_j = j.at("at_seq");
    uint64_t parsed_at_seq = 0;
    if (at_seq_j.is_number_unsigned()) {
      parsed_at_seq = at_seq_j.get<uint64_t>();
    } else if (at_seq_j.is_number_integer() && at_seq_j.get<int64_t>() >= 0) {
      parsed_at_seq = static_cast<uint64_t>(at_seq_j.get<int64_t>());
    } else {
      error = "Snapshot at_seq must be a non-negative integer";
      return false;
    }

    impl_->orders = std::move(new_orders);
    impl_->order_by_id = std::move(new_order_by_id);
    impl_->bids = std::move(new_bids);
    impl_->asks = std::move(new_asks);
    impl_->swap_first_two_buyers_triggered = false;
    out_at_seq = parsed_at_seq;
    return true;
  } catch (const std::exception& ex) {
    error = std::string("Malformed snapshot payload: ") + ex.what();
    return false;
  }
}

std::string ReferenceBookAdapter::ComputeBookDigest() const {
  // Deterministic SHA-256 over full snapshot representation (at_seq=0 canonical state).
  return replaydelta::core::sha256_hex(CaptureFullSnapshot(0));
}

} // namespace replaydelta::adapters::orderbook
