#include "replaydelta/core/report/report_markdown_renderer.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <fstream>
#include <sstream>
#include <system_error>

namespace replaydelta::core {
namespace {

std::string join_strings(const std::vector<std::string>& items, std::string_view empty_text) {
  if (items.empty()) {
    return std::string(empty_text);
  }
  std::ostringstream oss;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0) {
      oss << ", ";
    }
    oss << "`" << items[i] << "`";
  }
  return oss.str();
}

std::string format_command_inline(const std::optional<OrderCommand>& cmd_opt) {
  if (!cmd_opt.has_value()) {
    return "`<missing>`";
  }
  const OrderCommand& cmd = *cmd_opt;
  std::ostringstream oss;
  oss << "`" << cmd.order_id << "` (biz_seq=" << cmd.biz_seq
      << ", " << to_string(cmd.cmd_type)
      << ", " << to_string(cmd.side)
      << ", px=" << cmd.price_ticks
      << ", qty=" << cmd.qty_lots
      << ") [`" << cmd.raw_locator << "`]";
  return oss.str();
}

std::string format_marker_inline(const std::optional<CommandEndMarker>& m_opt) {
  if (!m_opt.has_value()) {
    return "`<none>`";
  }
  const CommandEndMarker& m = *m_opt;
  std::ostringstream oss;
  oss << "`" << to_string(m.end_status) << "` (events=" << m.emitted_event_count << ")";
  return oss.str();
}

std::string format_events_inline(const std::vector<TraceEvent>& events) {
  if (events.empty()) {
    return "无事件 (`0`)";
  }
  std::ostringstream oss;
  for (size_t i = 0; i < events.size(); ++i) {
    if (i > 0) {
      oss << "; ";
    }
    const TraceEvent& ev = events[i];
    oss << "#" << ev.output_ordinal << " `" << to_string(ev.event_kind) << "`("
        << ev.subject_order_id;
    if (!ev.counterparty_order_id.empty()) {
      oss << "->" << ev.counterparty_order_id;
    }
    oss << ", px=" << ev.price_ticks << ", qty=" << ev.qty_lots << ") [`" << ev.raw_locator << "`]";
  }
  return oss.str();
}

void render_side_accounting(std::ostringstream& oss,
                            const std::string& label,
                            const std::vector<OrderAccounting>& accountings,
                            const std::vector<InvariantViolation>& violations) {
  oss << "### " << label << "\n\n";
  if (accountings.empty()) {
    oss << "无订单会计核算记录。\n\n";
  } else {
    oss << "| order_id | biz_seq | accepted | q_accepted | q_filled | q_cancelled | reported_active_qty | independent_active_qty | raw_open_qty | conservation_status | cancel_completeness_ok | mapping_discrepancy_note |\n";
    oss << "| --- | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- | --- | --- |\n";
    for (const auto& a : accountings) {
      oss << "| `" << a.order_id << "` | " << a.biz_seq
          << " | " << (a.accepted ? "true" : "false")
          << " | " << a.q_accepted
          << " | " << a.q_filled
          << " | " << a.q_cancelled
          << " | " << a.reported_active_qty
          << " | " << a.independent_active_qty
          << " | " << a.raw_open_qty
          << " | `" << to_string(a.conservation_status) << "`"
          << " | " << (a.cancel_completeness_ok ? "true" : "false")
          << " | " << (a.mapping_discrepancy_note.empty() ? "-" : a.mapping_discrepancy_note)
          << " |\n";
    }
    oss << "\n";
  }

  if (violations.empty()) {
    oss << "- 不变量违例数：`0`\n\n";
  } else {
    oss << "- 不变量违例明细（共 `" << violations.size() << "` 条）：\n";
    for (const auto& v : violations) {
      oss << "  - **`" << v.finding_id << "`** (`" << to_string(v.kind) << "`): "
          << "input_pos=`" << v.input_pos << "`, biz_seq=`" << v.biz_seq
          << "`, order_id=`" << v.order_id << "` — " << v.message
          << " | `raw_locator`: `" << v.raw_locator << "`\n";
    }
    oss << "\n";
  }
}

} // namespace

std::string ReportMarkdownRenderer::Render(const ReportModel& model) {
  std::ostringstream oss;

  oss << "# ReplayDelta 差分验证报告 (`" << model.case_id << "`)\n\n";

  if (!model.exploration_boundary_note.empty()) {
    oss << "> **适用边界声明**：" << model.exploration_boundary_note << "\n\n";
  }

  // Section 1
  oss << "## 1. 结论摘要与可比性门控\n\n";
  oss << "| 项目 | 裁决结果 |\n";
  oss << "| --- | --- |\n";
  oss << "| `comparability_verdict` | `" << to_string(model.comparability_verdict) << "` |\n";
  oss << "| `attribution_status` | `" << to_string(model.attribution_status) << "` |\n";
  oss << "| `exit_code` | `" << model.exit_code << "` |\n";
  oss << "| `prefix_input_status` | `" << to_string(model.prefix_input_status) << "` |\n";
  oss << "| `evidence_completeness` | `" << to_string(model.evidence_completeness) << "` |\n";
  oss << "| 公共有效前缀区间 | `[" << model.observed_prefix_start << " .. " << model.observed_prefix_end << "]` |\n";
  oss << "| `queue_order_comparison_status` | `" << to_string(model.queue_order_comparison_status) << "` |\n";
  oss << "| `recommended_next_experiment` | " << model.recommended_next_experiment << " |\n\n";

  // Section 2
  oss << "## 2. 冻结案例与双侧执行条件\n\n";
  oss << "- `schema_version`: `" << model.schema_version << "`\n";
  oss << "- `case_id`: `" << model.case_id << "`\n";
  oss << "- `description`: " << (model.description.empty() ? "-" : model.description) << "\n";
  oss << "- `case_sha256`: `" << (model.case_sha256.empty() ? "-" : model.case_sha256) << "`\n";
  oss << "- `input_sha256`: `" << model.input_sha256 << "`\n";
  oss << "- `declared_varied_keys`: " << join_strings(model.declared_varied_keys, "无") << "\n";
  oss << "- `expected_invariants`: " << join_strings(model.expected_invariants, "无") << "\n\n";

  oss << "| 字段 | Baseline | Candidate |\n";
  oss << "| --- | --- | --- |\n";
  oss << "| `exec_path` | `" << (model.baseline_meta.exec_path.empty() ? "-" : model.baseline_meta.exec_path)
      << "` | `" << (model.candidate_meta.exec_path.empty() ? "-" : model.candidate_meta.exec_path) << "` |\n";
  oss << "| `engine_id` | `" << model.baseline_meta.effective_config.engine_id
      << "` | `" << model.candidate_meta.effective_config.engine_id << "` |\n";
  oss << "| `rule_version` | `" << model.baseline_meta.effective_config.rule_version
      << "` | `" << model.candidate_meta.effective_config.rule_version << "` |\n";
  if (!model.baseline_meta.effective_config.pro_rata_rounding_policy.empty() ||
      !model.candidate_meta.effective_config.pro_rata_rounding_policy.empty()) {
    oss << "| `pro_rata_rounding_policy` | `"
        << (model.baseline_meta.effective_config.pro_rata_rounding_policy.empty()
                ? "exact_only"
                : model.baseline_meta.effective_config.pro_rata_rounding_policy)
        << "` | `"
        << (model.candidate_meta.effective_config.pro_rata_rounding_policy.empty()
                ? "exact_only"
                : model.candidate_meta.effective_config.pro_rata_rounding_policy)
        << "` |\n";
  }
  oss << "| `read_order` | `" << to_string(model.baseline_meta.effective_config.read_order)
      << "` | `" << to_string(model.candidate_meta.effective_config.read_order) << "` |\n";
  oss << "| `clock_mode` | `" << to_string(model.baseline_meta.effective_config.clock_mode)
      << "` | `" << to_string(model.candidate_meta.effective_config.clock_mode) << "` |\n";
  oss << "| `rng_seed` | `" << model.baseline_meta.effective_config.rng_seed
      << "` | `" << model.candidate_meta.effective_config.rng_seed << "` |\n";
  oss << "| `fault_profile` | `" << model.baseline_meta.effective_config.fault_profile
      << "` | `" << model.candidate_meta.effective_config.fault_profile << "` |\n";
  oss << "| `sample_full_queue` | `" << (model.baseline_meta.effective_config.sample_full_queue ? "true" : "false")
      << "` | `" << (model.candidate_meta.effective_config.sample_full_queue ? "true" : "false") << "` |\n";
  oss << "| `repeatability_status` | `" << to_string(model.baseline_meta.repeatability_status)
      << "` | `" << to_string(model.candidate_meta.repeatability_status) << "` |\n";
  oss << "| `mcap_read_ok` | `" << (model.baseline_meta.mcap_read_ok ? "true" : "false")
      << "` | `" << (model.candidate_meta.mcap_read_ok ? "true" : "false") << "` |\n";
  oss << "| `mcap_read_error` | `" << (model.baseline_meta.mcap_read_error.empty() ? "-" : model.baseline_meta.mcap_read_error)
      << "` | `" << (model.candidate_meta.mcap_read_error.empty() ? "-" : model.candidate_meta.mcap_read_error) << "` |\n";
  oss << "| `has_clean_eof_summary` | `" << (model.baseline_meta.has_clean_eof_summary ? "true" : "false")
      << "` | `" << (model.candidate_meta.has_clean_eof_summary ? "true" : "false") << "` |\n";
  oss << "| `has_truncated_tail` | `" << (model.baseline_meta.has_truncated_tail ? "true" : "false")
      << "` | `" << (model.candidate_meta.has_truncated_tail ? "true" : "false") << "` |\n";
  oss << "| `build_info.git_commit` | `" << model.baseline_meta.build_info.git_commit
      << "` | `" << model.candidate_meta.build_info.git_commit << "` |\n";
  oss << "| `build_info.build_config` | `" << model.baseline_meta.build_info.build_config
      << "` | `" << model.candidate_meta.build_info.build_config << "` |\n\n";

  // Section 3
  oss << "## 3. 最早差异与未知区间 (`finding_id` + `raw_locator`)\n\n";

  if (model.first_input_diff.has_value()) {
    const auto& d = *model.first_input_diff;
    oss << "- **`" << d.finding_id << "` (首个输入消费差异)**：`input_pos=" << d.input_pos << "`\n";
    oss << "  - Baseline: " << format_command_inline(d.baseline_cmd) << " (`raw_locator`: `" << d.baseline_locator << "`)\n";
    oss << "  - Candidate: " << format_command_inline(d.candidate_cmd) << " (`raw_locator`: `" << d.candidate_locator << "`)\n";
  } else {
    oss << "- 首个输入消费差异 (`first_input_diff`): 无。\n";
  }

  if (model.first_observable_diff.has_value()) {
    const auto& d = *model.first_observable_diff;
    oss << "- **`" << d.finding_id << "` (首个可观测输出/状态差异)**：`input_pos=" << d.input_pos
        << "`, `output_ordinal=" << d.output_ordinal << "`, `field_name=" << d.field_name << "`\n";
    oss << "  - Baseline 值: `" << d.baseline_value << "` (`raw_locator`: `" << d.baseline_locator << "`)\n";
    oss << "  - Candidate 值: `" << d.candidate_value << "` (`raw_locator`: `" << d.candidate_locator << "`)\n";
    if (!d.context_before.empty()) {
      oss << "  - 前序上下文: " << join_strings(d.context_before, "-") << "\n";
    }
    if (!d.context_after.empty()) {
      oss << "  - 后续上下文: " << join_strings(d.context_after, "-") << "\n";
    }
  } else {
    oss << "- 首个可观测输出/状态差异 (`first_observable_diff`): 无。\n";
  }

  if (model.unknown_intervals.empty()) {
    oss << "- 未知区间 (`unknown_intervals`): 无。\n";
  } else {
    oss << "- 未知区间 (`unknown_intervals`，共 `" << model.unknown_intervals.size() << "` 条)：\n";
    for (const auto& u : model.unknown_intervals) {
      oss << "  - **`" << u.finding_id << "`**: side=`" << u.side
          << "`, range=`[" << u.start_pos << ".." << u.end_pos << "]`"
          << ", reason=`" << to_string(u.reason) << "`"
          << " — " << u.detail
          << " | `raw_locator`: `" << u.raw_locator << "`\n";
    }
  }

  if (!model.repeatability_conflicts.empty()) {
    oss << "- 自重复冲突 (`repeatability_conflicts`，共 `" << model.repeatability_conflicts.size() << "` 条)：\n";
    for (const auto& c : model.repeatability_conflicts) {
      oss << "  - **`" << c.finding_id << "`**: side=`" << to_string(c.run_side)
          << "`, field=`" << c.field_name << "`"
          << " | Run1=`" << c.run1_summary << "` (`" << c.run1_locator << "`)"
          << " vs Run2=`" << c.run2_summary << "` (`" << c.run2_locator << "`)\n";
    }
  }
  oss << "\n";

  // Section 4
  oss << "## 4. 逐侧独立不变量与订单会计核算表 (`OrderAccounting`)\n\n";
  render_side_accounting(oss, "Baseline 侧 (`" + model.baseline_meta.effective_config.engine_id + "`)",
                         model.baseline_accounting, model.baseline_violations);
  render_side_accounting(oss, "Candidate 侧 (`" + model.candidate_meta.effective_config.engine_id + "`)",
                         model.candidate_accounting, model.candidate_violations);

  // Section 5
  oss << "## 5. 逐命令对齐明细 (`aligned_slots`) 与状态可见性说明\n\n";
  oss << "- 状态采样队列顺位对比 (`queue_order_comparison_status`): **`"
      << to_string(model.queue_order_comparison_status) << "`**";
  if (model.queue_order_comparison_status == QueueOrderComparisonStatus::UnknownTotalsOnly) {
    oss << "（仅采样价位总量 `TotalsOnly`，严禁以盘口总量推断同价队列顺位）";
  } else if (model.queue_order_comparison_status == QueueOrderComparisonStatus::NotSampled) {
    oss << "（至少一侧缺少有效 `EndOfRun` 状态采样）";
  }
  oss << "\n\n";

  if (model.aligned_slots.empty()) {
    oss << "无消费命令对齐槽位。\n";
  } else {
    oss << "| input_pos | slot_status | valid_zero_output | Baseline 命令与结束标记 | Candidate 命令与结束标记 | Baseline 事件 | Candidate 事件 |\n";
    oss << "| ---: | --- | --- | --- | --- | --- | --- |\n";
    for (const auto& s : model.aligned_slots) {
      oss << "| " << s.input_pos
          << " | `" << to_string(s.slot_status) << "`"
          << " | " << (s.valid_zero_output ? "true" : "false")
          << " | " << format_command_inline(s.baseline_cmd) << " / " << format_marker_inline(s.baseline_end_marker)
          << " | " << format_command_inline(s.candidate_cmd) << " / " << format_marker_inline(s.candidate_end_marker)
          << " | " << format_events_inline(s.baseline_events)
          << " | " << format_events_inline(s.candidate_events)
          << " |\n";
    }
  }

  return oss.str();
}

bool ReportMarkdownRenderer::WriteToFile(const ReportModel& model,
                                         const std::filesystem::path& path,
                                         std::string& error) {
  if (path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open report Markdown file for writing: " + PathToUtf8(path);
    return false;
  }
  const std::string content = Render(model);
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.flush();
  if (ofs.fail()) {
    error = "Failed while writing report Markdown file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

} // namespace replaydelta::core
