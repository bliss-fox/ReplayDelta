#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replaydelta::adapters::orderbook {

namespace {

using replaydelta::core::CommandEndMarker;
using replaydelta::core::CommandEndStatus;
using replaydelta::core::CommandType;
using replaydelta::core::ConservationStatus;
using replaydelta::core::ExecutionRecord;
using replaydelta::core::InvariantEvaluationResult;
using replaydelta::core::InvariantViolation;
using replaydelta::core::InvariantViolationKind;
using replaydelta::core::kMaxSafePrice;
using replaydelta::core::kMaxSafeQty;
using replaydelta::core::OrderAccounting;

bool checked_add_i64(int64_t a, int64_t b, int64_t& out) noexcept {
  if ((b > 0 && a > std::numeric_limits<int64_t>::max() - b) ||
      (b < 0 && a < std::numeric_limits<int64_t>::min() - b)) {
    return false;
  }
  out = a + b;
  return true;
}

void mul_u64_to_u128(uint64_t a, uint64_t b, uint64_t& hi, uint64_t& lo) noexcept {
  const uint64_t a_lo = a & 0xFFFFFFFFULL;
  const uint64_t a_hi = a >> 32;
  const uint64_t b_lo = b & 0xFFFFFFFFULL;
  const uint64_t b_hi = b >> 32;
  const uint64_t p0 = a_lo * b_lo;
  const uint64_t p1 = a_lo * b_hi;
  const uint64_t p2 = a_hi * b_lo;
  const uint64_t p3 = a_hi * b_hi;
  const uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
  hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
  lo = (mid << 32) | (p0 & 0xFFFFFFFFULL);
}

// Computes exact floor((a * b) / d) and (a * b) % d with zero 64-bit overflow (a <= d, b <= d, d > 0).
void safe_mul_div_mod_u64(uint64_t a, uint64_t b, uint64_t d,
                          uint64_t& out_q, uint64_t& out_r) noexcept {
  uint64_t hi = 0;
  uint64_t lo = 0;
  mul_u64_to_u128(a, b, hi, lo);
  uint64_t rem = hi % d;
  uint64_t q = 0;
  for (int bit = 63; bit >= 0; --bit) {
    const uint64_t next_bit = (lo >> bit) & 1ULL;
    const bool carry = (rem >> 63) != 0;
    rem = (rem << 1) | next_bit;
    if (carry || rem >= d) {
      rem -= d;
      q |= (1ULL << bit);
    }
  }
  out_q = q;
  out_r = rem;
}
using replaydelta::core::OrderCommand;
using replaydelta::core::OrderSide;
using replaydelta::core::RunSide;
using replaydelta::core::SamplePoint;
using replaydelta::core::StateSample;
using replaydelta::core::TraceEvent;
using replaydelta::core::TraceEventKind;
using replaydelta::core::UnknownSpan;

struct ShadowOrder {
  std::string order_id;
  uint64_t biz_seq{0};
  uint64_t input_pos{0};
  OrderSide side{OrderSide::None};
  int64_t price_ticks{0};
  int64_t initial_qty{0};
  std::string raw_locator;

  bool has_valid_end_marker{false};
  bool accepted{false};
  std::string reject_reason;
  int64_t q_accepted{0};
  int64_t q_filled{0};
  int64_t q_cancelled{0};
  int64_t independent_active_qty{0};
  bool has_completed_cancel{false};
  bool cancel_completeness_ok{true};
};

using BidBook = std::map<int64_t, std::vector<size_t>, std::greater<int64_t>>;
using AskBook = std::map<int64_t, std::vector<size_t>, std::less<int64_t>>;

void insert_by_arrival_pos(std::vector<size_t>& level,
                           size_t order_idx,
                           const std::vector<ShadowOrder>& orders) {
  const uint64_t arrival_pos = orders[order_idx].input_pos;
  auto it = std::upper_bound(
      level.begin(),
      level.end(),
      arrival_pos,
      [&orders](uint64_t p, size_t existing_idx) { return p < orders[existing_idx].input_pos; });
  level.insert(it, order_idx);
}

template <typename BookMap>
void remove_from_book(BookMap& book, int64_t price_ticks, size_t order_idx) {
  auto lvl_it = book.find(price_ticks);
  if (lvl_it == book.end()) {
    return;
  }
  auto& level = lvl_it->second;
  level.erase(std::remove(level.begin(), level.end(), order_idx), level.end());
  if (level.empty()) {
    book.erase(lvl_it);
  }
}

template <typename BookMap>
std::optional<int64_t> best_active_price(const BookMap& book,
                                         const std::vector<ShadowOrder>& orders) {
  for (const auto& [price, level] : book) {
    for (size_t idx : level) {
      if (orders[idx].independent_active_qty > 0 && !orders[idx].has_completed_cancel) {
        return price;
      }
    }
  }
  return std::nullopt;
}

template <typename BookMap>
const ShadowOrder* earliest_active_at_price(const BookMap& book,
                                            int64_t price_ticks,
                                            const std::vector<ShadowOrder>& orders) {
  auto lvl_it = book.find(price_ticks);
  if (lvl_it == book.end()) {
    return nullptr;
  }
  const ShadowOrder* best = nullptr;
  for (size_t idx : lvl_it->second) {
    const ShadowOrder& o = orders[idx];
    if (o.independent_active_qty <= 0 || o.has_completed_cancel) {
      continue;
    }
    if (best == nullptr || o.input_pos < best->input_pos) {
      best = &o;
    }
  }
  return best;
}

const StateSample* find_end_of_run_sample(const ExecutionRecord& record) {
  for (auto it = record.state_samples.rbegin(); it != record.state_samples.rend(); ++it) {
    if (it->sample_point == SamplePoint::EndOfRun) {
      return &(*it);
    }
  }
  return nullptr;
}

RunSide infer_run_side(const ExecutionRecord& record,
                       const std::vector<UnknownSpan>& side_unknown_spans) {
  if (!record.events.empty()) {
    return record.events.front().run_side;
  }
  if (!side_unknown_spans.empty()) {
    if (side_unknown_spans.front().side == "Candidate") {
      return RunSide::Candidate;
    }
    if (side_unknown_spans.front().side == "Baseline") {
      return RunSide::Baseline;
    }
  }
  return RunSide::Baseline;
}

std::string event_locator(const TraceEvent& ev, const OrderCommand& cmd) {
  return ev.raw_locator.empty() ? cmd.raw_locator : ev.raw_locator;
}

bool pos_in_unknown_spans(uint64_t pos, const std::vector<UnknownSpan>& spans) {
  for (const auto& sp : spans) {
    if (pos >= sp.start_pos && pos <= sp.end_pos) {
      return true;
    }
  }
  return false;
}

bool pos_before_unknown_spans(uint64_t pos, const std::vector<UnknownSpan>& spans) {
  for (const auto& sp : spans) {
    if (pos < sp.start_pos) {
      return true;
    }
  }
  return false;
}

std::string format_alloc_map(const std::map<std::string, int64_t>& alloc) {
  std::ostringstream oss;
  oss << "{";
  bool first = true;
  for (const auto& [oid, qty] : alloc) {
    if (!first) {
      oss << ", ";
    }
    first = false;
    oss << oid << ":" << qty;
  }
  oss << "}";
  return oss.str();
}

template <typename BookMap, typename CrossPred>
std::optional<std::string> verify_pro_rata_command_allocation(
    const ShadowOrder& taker,
    const BookMap& opposing_book,
    const std::vector<ShadowOrder>& shadow_orders,
    const std::vector<TraceEvent>& cmd_events,
    const std::string& rounding_policy,
    CrossPred crosses_level) {
  // Independent expected allocation over crossing price levels BEFORE mutating shadow book.
  std::map<std::string, int64_t> expected_by_maker;
  int64_t rem_taker = taker.independent_active_qty;

  for (const auto& [lvl_price, idx_list] : opposing_book) {
    if (rem_taker <= 0 || !crosses_level(taker.price_ticks, lvl_price)) {
      break;
    }
    std::vector<const ShadowOrder*> active;
    int64_t total_resting = 0;
    for (size_t idx : idx_list) {
      const ShadowOrder& o = shadow_orders[idx];
      if (o.independent_active_qty > 0 && !o.has_completed_cancel) {
        active.push_back(&o);
        if (!checked_add_i64(total_resting, o.independent_active_qty, total_resting)) {
          return "ProRataFormulaMismatch: resting level quantity sum overflowed int64_t";
        }
      }
    }
    if (active.empty() || total_resting <= 0) {
      continue;
    }
    std::stable_sort(active.begin(), active.end(), [](const ShadowOrder* a, const ShadowOrder* b) {
      return a->input_pos < b->input_pos;
    });

    const int64_t level_take = std::min(rem_taker, total_resting);
    std::vector<int64_t> shares(active.size(), 0);
    if (level_take == total_resting) {
      for (size_t i = 0; i < active.size(); ++i) {
        shares[i] = active[i]->independent_active_qty;
      }
    } else {
      const uint64_t u_total = static_cast<uint64_t>(total_resting);
      const uint64_t u_take = static_cast<uint64_t>(level_take);
      std::vector<uint64_t> rems(active.size(), 0);
      int64_t sum_shares = 0;
      bool any_rem = false;
      for (size_t i = 0; i < active.size(); ++i) {
        const uint64_t u_rest = static_cast<uint64_t>(active[i]->independent_active_qty);
        uint64_t q_share = 0;
        uint64_t r_share = 0;
        safe_mul_div_mod_u64(u_take, u_rest, u_total, q_share, r_share);
        shares[i] = std::min(static_cast<int64_t>(q_share), active[i]->independent_active_qty);
        rems[i] = r_share;
        sum_shares += shares[i];
        if (rems[i] != 0) {
          any_rem = true;
        }
      }
      int64_t leftover = level_take - sum_shares;
      if (leftover > 0 || any_rem) {
        if (rounding_policy.empty()) {
          return "ProRataFormulaMismatch: indivisible fill (level_take=" +
                 std::to_string(level_take) + ", total_resting=" +
                 std::to_string(total_resting) + ") without explicit pro_rata_rounding_policy";
        }
        if (rounding_policy == "floor_plus_fifo_remainder") {
          while (leftover > 0) {
            bool moved = false;
            for (size_t i = 0; i < active.size() && leftover > 0; ++i) {
              if (shares[i] < active[i]->independent_active_qty) {
                ++shares[i];
                --leftover;
                moved = true;
              }
            }
            if (!moved) break;
          }
        } else if (rounding_policy == "largest_remainder_fifo_tie") {
          std::vector<size_t> order_idx(active.size());
          std::iota(order_idx.begin(), order_idx.end(), size_t{0});
          std::stable_sort(order_idx.begin(), order_idx.end(), [&](size_t a, size_t b) {
            return rems[a] > rems[b];
          });
          while (leftover > 0) {
            bool moved = false;
            for (size_t i : order_idx) {
              if (leftover == 0) break;
              if (shares[i] < active[i]->independent_active_qty) {
                ++shares[i];
                --leftover;
                moved = true;
              }
            }
            if (!moved) break;
          }
        } else {
          return "ProRataFormulaMismatch: unsupported pro_rata_rounding_policy '" +
                 rounding_policy + "'";
        }
      }
    }

    for (size_t i = 0; i < active.size(); ++i) {
      expected_by_maker[active[i]->order_id] += shares[i];
    }
    rem_taker -= level_take;
  }

  // Aggregate observed Trade callbacks for this Completed command; absent resting makers count as 0.
  std::map<std::string, int64_t> actual_by_maker;
  for (const auto& [oid, _] : expected_by_maker) {
    actual_by_maker[oid] = 0;
  }
  for (const auto& ev : cmd_events) {
    if (ev.event_kind == TraceEventKind::Trade) {
      if (ev.qty_lots <= 0) {
        return "ProRataFormulaMismatch: non-positive Trade qty_lots=" + std::to_string(ev.qty_lots);
      }
      int64_t sum = 0;
      if (!checked_add_i64(actual_by_maker[ev.counterparty_order_id], ev.qty_lots, sum)) {
        return "ProRataFormulaMismatch: observed fill sum overflowed int64_t for maker=" +
               ev.counterparty_order_id;
      }
      actual_by_maker[ev.counterparty_order_id] = sum;
    }
  }

  if (actual_by_maker != expected_by_maker) {
    return "ProRataFormulaMismatch for taker=" + taker.order_id +
           ": expected=" + format_alloc_map(expected_by_maker) +
           ", actual=" + format_alloc_map(actual_by_maker) +
           " (policy=" + (rounding_policy.empty() ? "exact_only" : rounding_policy) + ")";
  }
  return std::nullopt;
}

} // namespace

InvariantEvaluationResult OrderBookInvariantsEvaluator::Evaluate(
    const ExecutionRecord& record,
    const std::vector<UnknownSpan>& side_unknown_spans) const {
  InvariantEvaluationResult result;

  const RunSide default_run_side = infer_run_side(record, side_unknown_spans);

  std::map<uint64_t, CommandEndMarker> markers_by_pos;
  for (const auto& marker : record.end_markers) {
    markers_by_pos[marker.input_pos] = marker;
  }

  std::map<uint64_t, std::vector<TraceEvent>> events_by_pos;
  for (const auto& ev : record.events) {
    events_by_pos[ev.input_pos].push_back(ev);
  }
  for (auto& [pos, vec] : events_by_pos) {
    (void)pos;
    std::stable_sort(vec.begin(), vec.end(), [](const TraceEvent& a, const TraceEvent& b) {
      return a.output_ordinal < b.output_ordinal;
    });
  }

  std::map<uint64_t, bool> valid_cmd_positions;
  for (const auto& cmd : record.actual_consumed_sequence) {
    valid_cmd_positions[cmd.input_pos] = true;
  }
  for (const auto& [pos, vec] : events_by_pos) {
    if (valid_cmd_positions.find(pos) == valid_cmd_positions.end()) {
      for (const auto& ev : vec) {
        InvariantViolation v;
        v.run_side = ev.run_side;
        v.kind = InvariantViolationKind::UnexpectedBookState;
        v.input_pos = pos;
        v.biz_seq = ev.biz_seq;
        v.order_id = ev.subject_order_id;
        v.message = "TraceEvent at input_pos=" + std::to_string(pos) +
                    " has no matching command in actual_consumed_sequence";
        v.raw_locator = ev.raw_locator;
        result.violations.push_back(std::move(v));
      }
    }
  }

  std::vector<ShadowOrder> shadow_orders;
  std::unordered_map<std::string, size_t> order_index_by_id;
  BidBook resting_bids;
  AskBook resting_asks;

  auto add_violation = [&](RunSide side,
                           InvariantViolationKind kind,
                           uint64_t input_pos,
                           uint64_t biz_seq,
                           std::string order_id,
                           std::string message,
                           std::string raw_locator) {
    InvariantViolation v;
    v.run_side = side;
    v.kind = kind;
    v.input_pos = input_pos;
    v.biz_seq = biz_seq;
    v.order_id = std::move(order_id);
    v.message = std::move(message);
    v.raw_locator = std::move(raw_locator);
    result.violations.push_back(std::move(v));
  };

  for (const auto& cmd : record.actual_consumed_sequence) {
    const uint64_t pos = cmd.input_pos;
    const auto marker_it = markers_by_pos.find(pos);
    const bool has_valid_marker =
        (marker_it != markers_by_pos.end() &&
         marker_it->second.end_status != CommandEndStatus::Aborted &&
         marker_it->second.end_status != CommandEndStatus::MissingEndMarker);

    size_t current_order_idx = static_cast<size_t>(-1);
    if (cmd.cmd_type == CommandType::NewLimit) {
      if (order_index_by_id.find(cmd.order_id) != order_index_by_id.end()) {
        if (has_valid_marker) {
          const CommandEndMarker& dup_marker = marker_it->second;
          const auto dup_ev_it = events_by_pos.find(pos);
          bool has_side_effect = false;
          if (dup_ev_it != events_by_pos.end()) {
            for (const auto& ev : dup_ev_it->second) {
              if (ev.event_kind == TraceEventKind::OrderAccepted ||
                  ev.event_kind == TraceEventKind::Trade ||
                  ev.event_kind == TraceEventKind::OrderCancelled) {
                has_side_effect = true;
                break;
              }
            }
          }
          if (dup_marker.end_status != CommandEndStatus::Rejected || has_side_effect) {
            add_violation(default_run_side,
                          InvariantViolationKind::UnexpectedBookState,
                          pos,
                          cmd.biz_seq,
                          cmd.order_id,
                          "Duplicate NewLimit order_id was not cleanly rejected: " + cmd.order_id,
                          cmd.raw_locator);
          }
        }
        continue;
      }

      ShadowOrder so;
      so.order_id = cmd.order_id;
      so.biz_seq = cmd.biz_seq;
      so.input_pos = pos;
      so.side = cmd.side;
      so.price_ticks = cmd.price_ticks;
      so.initial_qty = cmd.qty_lots;
      so.raw_locator = cmd.raw_locator;
      so.has_valid_end_marker = has_valid_marker;

      current_order_idx = shadow_orders.size();
      shadow_orders.push_back(std::move(so));
      order_index_by_id.emplace(cmd.order_id, current_order_idx);
    }

    // Independent shadow state machine only advances for commands with valid CommandEndMarker.
    if (!has_valid_marker) {
      continue;
    }

    const CommandEndMarker& marker = marker_it->second;
    const auto ev_it = events_by_pos.find(pos);
    const std::vector<TraceEvent> empty_events;
    const std::vector<TraceEvent>& cmd_events =
        (ev_it != events_by_pos.end()) ? ev_it->second : empty_events;

    if (cmd.cmd_type == CommandType::NewLimit) {
      ShadowOrder& order = shadow_orders[current_order_idx];

      bool saw_reject = (marker.end_status == CommandEndStatus::Rejected);
      std::string reject_reason;
      for (const auto& ev : cmd_events) {
        if (ev.event_kind == TraceEventKind::OrderRejected) {
          saw_reject = true;
          if (reject_reason.empty()) {
            reject_reason = ev.detail.empty() ? "rejected" : ev.detail;
          }
        }
      }

      if (saw_reject) {
        order.accepted = false;
        order.reject_reason = reject_reason.empty() ? "rejected" : reject_reason;
        for (const auto& ev : cmd_events) {
          if (ev.event_kind == TraceEventKind::Trade ||
              ev.event_kind == TraceEventKind::OrderCancelled) {
            add_violation(ev.run_side,
                          InvariantViolationKind::UnexpectedBookState,
                          pos,
                          cmd.biz_seq,
                          cmd.order_id,
                          "Rejected NewLimit emitted Trade/OrderCancelled event",
                          event_locator(ev, cmd));
          }
        }
        continue;
      }

      if (marker.end_status != CommandEndStatus::Completed) {
        continue;
      }

      if (cmd.qty_lots <= 0 || cmd.qty_lots > kMaxSafeQty ||
          cmd.price_ticks <= 0 || cmd.price_ticks > kMaxSafePrice) {
        add_violation(default_run_side,
                      InvariantViolationKind::UnexpectedBookState,
                      pos,
                      cmd.biz_seq,
                      cmd.order_id,
                      "Completed NewLimit has out-of-bounds qty_lots (" +
                          std::to_string(cmd.qty_lots) + ") or price_ticks (" +
                          std::to_string(cmd.price_ticks) + ")",
                      cmd.raw_locator);
        continue;
      }

      order.accepted = true;
      order.q_accepted = cmd.qty_lots;
      order.independent_active_qty = cmd.qty_lots;

      const bool is_pro_rata = (record.effective_config.rule_version == "pro_rata_by_resting_v1");
      if (is_pro_rata) {
        std::optional<std::string> pro_rata_err;
        if (order.side == OrderSide::Buy) {
          pro_rata_err = verify_pro_rata_command_allocation(
              order,
              resting_asks,
              shadow_orders,
              cmd_events,
              record.effective_config.pro_rata_rounding_policy,
              [](int64_t taker_px, int64_t ask_px) { return taker_px >= ask_px; });
        } else if (order.side == OrderSide::Sell) {
          pro_rata_err = verify_pro_rata_command_allocation(
              order,
              resting_bids,
              shadow_orders,
              cmd_events,
              record.effective_config.pro_rata_rounding_policy,
              [](int64_t taker_px, int64_t bid_px) { return taker_px <= bid_px; });
        }
        if (pro_rata_err.has_value()) {
          const RunSide viol_side =
              !cmd_events.empty() ? cmd_events.front().run_side : default_run_side;
          const std::string viol_loc =
              !cmd_events.empty() ? event_locator(cmd_events.front(), cmd) : cmd.raw_locator;
          add_violation(viol_side,
                        InvariantViolationKind::ProRataFormulaViolation,
                        pos,
                        cmd.biz_seq,
                        order.order_id,
                        *pro_rata_err,
                        viol_loc);
        }
      }

      for (const auto& ev : cmd_events) {
        if (ev.event_kind == TraceEventKind::BookDiagnostic) {
          continue;
        }
        if (ev.event_kind == TraceEventKind::OrderAccepted) {
          continue;
        }
        if (ev.event_kind == TraceEventKind::OrderCancelled) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "Unexpected OrderCancelled during Phase 1 NewLimit execution",
                        event_locator(ev, cmd));
          continue;
        }
        if (ev.event_kind != TraceEventKind::Trade) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "Unexpected event kind during NewLimit execution",
                        event_locator(ev, cmd));
          continue;
        }

        const auto taker_it = order_index_by_id.find(ev.subject_order_id);
        const auto maker_it = order_index_by_id.find(ev.counterparty_order_id);
        if (taker_it == order_index_by_id.end() || maker_it == order_index_by_id.end()) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "Trade references unknown taker/maker order_id (taker=" +
                            ev.subject_order_id + ", maker=" + ev.counterparty_order_id + ")",
                        event_locator(ev, cmd));
          continue;
        }

        const size_t taker_idx = taker_it->second;
        const size_t maker_idx = maker_it->second;
        ShadowOrder& taker = shadow_orders[taker_idx];
        ShadowOrder& maker = shadow_orders[maker_idx];

        if (taker_idx != current_order_idx ||
            taker_idx == maker_idx ||
            !taker.accepted ||
            !maker.accepted ||
            taker.side == maker.side ||
            maker.has_completed_cancel ||
            ev.qty_lots <= 0 ||
            taker.independent_active_qty < ev.qty_lots ||
            maker.independent_active_qty < ev.qty_lots) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "Trade violates taker identity, order state, or quantity bounds (cmd_order=" +
                            cmd.order_id + ", taker=" + taker.order_id +
                            ", maker=" + maker.order_id +
                            ", qty=" + std::to_string(ev.qty_lots) + ")",
                        event_locator(ev, cmd));
          continue;
        }

        if (ev.price_ticks != maker.price_ticks) {
          add_violation(ev.run_side,
                        InvariantViolationKind::PriceRuleViolation,
                        pos,
                        cmd.biz_seq,
                        maker.order_id,
                        "Trade price " + std::to_string(ev.price_ticks) +
                            " != maker resting limit price " + std::to_string(maker.price_ticks) +
                            " (taker=" + taker.order_id + ", maker=" + maker.order_id + ")",
                        event_locator(ev, cmd));
        }

        const bool crosses =
            (taker.side == OrderSide::Buy && taker.price_ticks >= maker.price_ticks) ||
            (taker.side == OrderSide::Sell && taker.price_ticks <= maker.price_ticks);
        if (!crosses) {
          add_violation(ev.run_side,
                        InvariantViolationKind::PriceRuleViolation,
                        pos,
                        cmd.biz_seq,
                        taker.order_id,
                        "Trade does not satisfy limit price crossing between taker " +
                            taker.order_id + " (" + std::to_string(taker.price_ticks) +
                            ") and maker " + maker.order_id + " (" +
                            std::to_string(maker.price_ticks) + ")",
                        event_locator(ev, cmd));
        }

        if (maker.side == OrderSide::Buy) {
          const auto best_px = best_active_price(resting_bids, shadow_orders);
          if (best_px.has_value() && *best_px > maker.price_ticks) {
            add_violation(ev.run_side,
                          InvariantViolationKind::PriceRuleViolation,
                          pos,
                          cmd.biz_seq,
                          maker.order_id,
                          "Trade bypassed better resting bid price " +
                              std::to_string(*best_px) + " in favor of " +
                              std::to_string(maker.price_ticks),
                          event_locator(ev, cmd));
          } else if (!is_pro_rata) {
            const ShadowOrder* expected_earliest =
                earliest_active_at_price(resting_bids, maker.price_ticks, shadow_orders);
            if (expected_earliest != nullptr && expected_earliest->input_pos < maker.input_pos) {
              add_violation(ev.run_side,
                            InvariantViolationKind::FifoPriorityViolation,
                            pos,
                            cmd.biz_seq,
                            maker.order_id,
                            "FIFO priority violated at input_pos=" + std::to_string(pos) +
                                ": taker=" + taker.order_id +
                                ", actual_maker=" + maker.order_id +
                                "(input_pos=" + std::to_string(maker.input_pos) +
                                ",biz_seq=" + std::to_string(maker.biz_seq) +
                                "), expected_earliest_maker=" + expected_earliest->order_id +
                                "(input_pos=" + std::to_string(expected_earliest->input_pos) +
                                ",biz_seq=" + std::to_string(expected_earliest->biz_seq) + ")",
                            event_locator(ev, cmd));
            }
          }
        } else if (maker.side == OrderSide::Sell) {
          const auto best_px = best_active_price(resting_asks, shadow_orders);
          if (best_px.has_value() && *best_px < maker.price_ticks) {
            add_violation(ev.run_side,
                          InvariantViolationKind::PriceRuleViolation,
                          pos,
                          cmd.biz_seq,
                          maker.order_id,
                          "Trade bypassed better resting ask price " +
                              std::to_string(*best_px) + " in favor of " +
                              std::to_string(maker.price_ticks),
                          event_locator(ev, cmd));
          } else if (!is_pro_rata) {
            const ShadowOrder* expected_earliest =
                earliest_active_at_price(resting_asks, maker.price_ticks, shadow_orders);
            if (expected_earliest != nullptr && expected_earliest->input_pos < maker.input_pos) {
              add_violation(ev.run_side,
                            InvariantViolationKind::FifoPriorityViolation,
                            pos,
                            cmd.biz_seq,
                            maker.order_id,
                            "FIFO priority violated at input_pos=" + std::to_string(pos) +
                                ": taker=" + taker.order_id +
                                ", actual_maker=" + maker.order_id +
                                "(input_pos=" + std::to_string(maker.input_pos) +
                                ",biz_seq=" + std::to_string(maker.biz_seq) +
                                "), expected_earliest_maker=" + expected_earliest->order_id +
                                "(input_pos=" + std::to_string(expected_earliest->input_pos) +
                                ",biz_seq=" + std::to_string(expected_earliest->biz_seq) + ")",
                            event_locator(ev, cmd));
            }
          }
        }

        taker.q_filled += ev.qty_lots;
        taker.independent_active_qty -= ev.qty_lots;
        maker.q_filled += ev.qty_lots;
        maker.independent_active_qty -= ev.qty_lots;

        if (maker.independent_active_qty == 0) {
          if (maker.side == OrderSide::Buy) {
            remove_from_book(resting_bids, maker.price_ticks, maker_idx);
          } else if (maker.side == OrderSide::Sell) {
            remove_from_book(resting_asks, maker.price_ticks, maker_idx);
          }
        }
      }

      if (shadow_orders[current_order_idx].independent_active_qty > 0) {
        if (!is_pro_rata) {
          if (shadow_orders[current_order_idx].side == OrderSide::Buy) {
            const auto best_ask = best_active_price(resting_asks, shadow_orders);
            if (best_ask.has_value() && shadow_orders[current_order_idx].price_ticks >= *best_ask) {
              add_violation(default_run_side,
                            InvariantViolationKind::PriceRuleViolation,
                            pos,
                            cmd.biz_seq,
                            shadow_orders[current_order_idx].order_id,
                            "Resting buy order " + shadow_orders[current_order_idx].order_id +
                                " at price " + std::to_string(shadow_orders[current_order_idx].price_ticks) +
                                " crosses opposing best ask " + std::to_string(*best_ask) +
                                " without matching",
                            cmd.raw_locator);
            }
          } else if (shadow_orders[current_order_idx].side == OrderSide::Sell) {
            const auto best_bid = best_active_price(resting_bids, shadow_orders);
            if (best_bid.has_value() && shadow_orders[current_order_idx].price_ticks <= *best_bid) {
              add_violation(default_run_side,
                            InvariantViolationKind::PriceRuleViolation,
                            pos,
                            cmd.biz_seq,
                            shadow_orders[current_order_idx].order_id,
                            "Resting sell order " + shadow_orders[current_order_idx].order_id +
                                " at price " + std::to_string(shadow_orders[current_order_idx].price_ticks) +
                                " crosses opposing best bid " + std::to_string(*best_bid) +
                                " without matching",
                            cmd.raw_locator);
            }
          }
        }
        if (shadow_orders[current_order_idx].side == OrderSide::Buy) {
          insert_by_arrival_pos(resting_bids[shadow_orders[current_order_idx].price_ticks],
                                current_order_idx,
                                shadow_orders);
        } else if (shadow_orders[current_order_idx].side == OrderSide::Sell) {
          insert_by_arrival_pos(resting_asks[shadow_orders[current_order_idx].price_ticks],
                                current_order_idx,
                                shadow_orders);
        }
      }
      continue;
    }

    if (cmd.cmd_type == CommandType::Cancel) {
      const auto target_it = order_index_by_id.find(cmd.order_id);

      if (marker.end_status == CommandEndStatus::Rejected) {
        for (const auto& ev : cmd_events) {
          if (ev.event_kind == TraceEventKind::OrderCancelled) {
            add_violation(ev.run_side,
                          InvariantViolationKind::UnexpectedBookState,
                          pos,
                          cmd.biz_seq,
                          ev.subject_order_id,
                          "Rejected Cancel command emitted OrderCancelled event",
                          event_locator(ev, cmd));
          }
        }
        continue;
      }

      if (marker.end_status != CommandEndStatus::Completed) {
        continue;
      }

      bool saw_cancelled_event = false;
      for (const auto& ev : cmd_events) {
        if (ev.event_kind == TraceEventKind::BookDiagnostic) {
          continue;
        }
        if (ev.event_kind != TraceEventKind::OrderCancelled) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "Completed Cancel emitted non-OrderCancelled event",
                        event_locator(ev, cmd));
          continue;
        }

        saw_cancelled_event = true;
        const auto subj_it = order_index_by_id.find(ev.subject_order_id);
        if (subj_it == order_index_by_id.end()) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        ev.subject_order_id,
                        "OrderCancelled references unknown order_id: " + ev.subject_order_id,
                        event_locator(ev, cmd));
          continue;
        }

        const size_t subj_idx = subj_it->second;
        ShadowOrder& subj = shadow_orders[subj_idx];
        if (!subj.accepted ||
            ev.subject_order_id != cmd.order_id ||
            subj.independent_active_qty <= 0 ||
            ev.qty_lots <= 0 ||
            ev.qty_lots > subj.independent_active_qty) {
          add_violation(ev.run_side,
                        InvariantViolationKind::UnexpectedBookState,
                        pos,
                        cmd.biz_seq,
                        subj.order_id,
                        "OrderCancelled quantity or target mismatches shadow order state (order=" +
                            subj.order_id + ", qty=" + std::to_string(ev.qty_lots) +
                            ", independent_active=" +
                            std::to_string(subj.independent_active_qty) + ")",
                        event_locator(ev, cmd));
          continue;
        }

        if (ev.qty_lots != subj.independent_active_qty) {
          subj.cancel_completeness_ok = false;
          add_violation(ev.run_side,
                        InvariantViolationKind::CancelCompletenessViolation,
                        pos,
                        cmd.biz_seq,
                        subj.order_id,
                        "Cancel did not clear full remaining active qty for order " +
                            subj.order_id + " (cancelled=" + std::to_string(ev.qty_lots) +
                            ", remaining=" + std::to_string(subj.independent_active_qty) + ")",
                        event_locator(ev, cmd));
        }

        subj.q_cancelled += ev.qty_lots;
        subj.independent_active_qty -= ev.qty_lots;
        subj.has_completed_cancel = true;
        if (subj.independent_active_qty == 0) {
          if (subj.side == OrderSide::Buy) {
            remove_from_book(resting_bids, subj.price_ticks, subj_idx);
          } else if (subj.side == OrderSide::Sell) {
            remove_from_book(resting_asks, subj.price_ticks, subj_idx);
          }
        }
      }

      if (!saw_cancelled_event) {
        if (target_it != order_index_by_id.end()) {
          shadow_orders[target_it->second].cancel_completeness_ok = false;
        }
        add_violation(default_run_side,
                      InvariantViolationKind::CancelCompletenessViolation,
                      pos,
                      cmd.biz_seq,
                      cmd.order_id,
                      "Cancel command completed at input_pos=" + std::to_string(pos) +
                          " without emitting OrderCancelled event for order " + cmd.order_id,
                      cmd.raw_locator);
      } else if (target_it != order_index_by_id.end()) {
        ShadowOrder& target = shadow_orders[target_it->second];
        if (target.independent_active_qty != 0 && target.cancel_completeness_ok) {
          target.cancel_completeness_ok = false;
          add_violation(default_run_side,
                        InvariantViolationKind::CancelCompletenessViolation,
                        pos,
                        cmd.biz_seq,
                        target.order_id,
                        "Completed Cancel left independent_active_qty=" +
                            std::to_string(target.independent_active_qty) +
                            " for order " + target.order_id,
                        cmd.raw_locator);
        }
      }
    }
  }

  const StateSample* eor = find_end_of_run_sample(record);
  const std::map<std::string, int64_t>& reported_map =
      (eor != nullptr && !eor->reported_active_qty_by_order.empty())
          ? eor->reported_active_qty_by_order
          : record.order_reported_active_qty;
  const std::map<std::string, int64_t>& raw_map =
      (eor != nullptr && !eor->raw_open_qty_by_order.empty())
          ? eor->raw_open_qty_by_order
          : record.order_raw_open_qty;

  const bool side_incomplete =
      !record.mcap_read_ok || !record.has_clean_eof_summary || record.has_truncated_tail;

  result.order_accountings.reserve(shadow_orders.size());
  for (const auto& so : shadow_orders) {
    OrderAccounting acct;
    acct.order_id = so.order_id;
    acct.biz_seq = so.biz_seq;
    acct.accepted = so.accepted;
    acct.reject_reason = so.reject_reason;
    acct.q_accepted = so.q_accepted;
    acct.q_filled = so.q_filled;
    acct.q_cancelled = so.q_cancelled;
    acct.independent_active_qty = so.independent_active_qty;
    acct.cancel_completeness_ok = so.cancel_completeness_ok;

    const auto rep_it = reported_map.find(so.order_id);
    const auto raw_it = raw_map.find(so.order_id);

    const bool affected_by_span =
        pos_in_unknown_spans(so.input_pos, side_unknown_spans) ||
        (pos_before_unknown_spans(so.input_pos, side_unknown_spans) &&
         so.accepted &&
         so.independent_active_qty > 0);
    const bool is_indeterminate =
        side_incomplete || !so.has_valid_end_marker || affected_by_span;

    if (rep_it != reported_map.end()) {
      acct.reported_active_qty = rep_it->second;
    } else if (!is_indeterminate && so.accepted) {
      acct.reported_active_qty = -1;
    } else {
      acct.reported_active_qty = 0;
    }

    if (raw_it != raw_map.end()) {
      acct.raw_open_qty = raw_it->second;
    } else {
      acct.raw_open_qty = 0;
    }

    if (is_indeterminate) {
      acct.conservation_status = ConservationStatus::Indeterminate;
      result.order_accountings.push_back(std::move(acct));
      continue;
    }

    if (raw_it != raw_map.end() && acct.raw_open_qty != acct.independent_active_qty) {
      acct.mapping_discrepancy_note =
          "raw_open_qty=" + std::to_string(acct.raw_open_qty) +
          " differs from independent_active_qty=" + std::to_string(acct.independent_active_qty);
    }

    int64_t sum_fc = 0;
    int64_t accounted_sum = 0;
    const bool sum_overflow =
        (acct.reported_active_qty < 0) ||
        !checked_add_i64(acct.q_filled, acct.reported_active_qty, sum_fc) ||
        !checked_add_i64(sum_fc, acct.q_cancelled, accounted_sum);
    const bool eq1_self_conservation = !sum_overflow && (acct.q_accepted == accounted_sum);
    const bool eq2_mapping_consistent =
        (acct.reported_active_qty == acct.independent_active_qty);
    const bool eq3_cancel_complete = acct.cancel_completeness_ok;

    if (eq1_self_conservation && eq2_mapping_consistent && eq3_cancel_complete) {
      acct.conservation_status = ConservationStatus::Satisfied;
    } else {
      acct.conservation_status = ConservationStatus::Violated;
      if (!eq1_self_conservation || !eq2_mapping_consistent) {
        InvariantViolation v;
        v.run_side = default_run_side;
        v.kind = InvariantViolationKind::ConservationViolation;
        v.input_pos = so.input_pos;
        v.biz_seq = so.biz_seq;
        v.order_id = so.order_id;
        v.raw_locator = so.raw_locator;
        v.message = "OrderAccounting conservation violated for order " + so.order_id +
                    ": q_accepted=" + std::to_string(acct.q_accepted) +
                    ", q_filled+reported_active+q_cancelled=" +
                    (sum_overflow ? std::string("<overflow/negative>") : std::to_string(accounted_sum)) +
                    " (q_filled=" + std::to_string(acct.q_filled) +
                    ", reported_active_qty=" + std::to_string(acct.reported_active_qty) +
                    ", q_cancelled=" + std::to_string(acct.q_cancelled) +
                    ", independent_active_qty=" + std::to_string(acct.independent_active_qty) +
                    ", raw_open_qty=" + std::to_string(acct.raw_open_qty) + ")";
        v.accounting_snapshot = acct;
        result.violations.push_back(std::move(v));
      }
    }

    result.order_accountings.push_back(std::move(acct));
  }

  return result;
}

} // namespace replaydelta::adapters::orderbook
