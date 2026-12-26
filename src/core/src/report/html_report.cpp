#include "replaydelta/core/report/html_report.hpp"

#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace replaydelta::core {

namespace {

// Escapes a JSON string so it can be safely embedded inside <script type="application/json">.
// Neutralizes '<', '>', '&', and JS line separators U+2028 / U+2029.
std::string escape_json_for_script_tag(const std::string& raw_json) {
  std::string out;
  out.reserve(raw_json.size() + 64);
  for (size_t i = 0; i < raw_json.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(raw_json[i]);
    if (c == '<') {
      out += "\\u003c";
    } else if (c == '>') {
      out += "\\u003e";
    } else if (c == '&') {
      out += "\\u0026";
    } else if (c == 0xE2 && i + 2 < raw_json.size() &&
               static_cast<unsigned char>(raw_json[i + 1]) == 0x80 &&
               (static_cast<unsigned char>(raw_json[i + 2]) == 0xA8 ||
                static_cast<unsigned char>(raw_json[i + 2]) == 0xA9)) {
      out += (static_cast<unsigned char>(raw_json[i + 2]) == 0xA8) ? "\\u2028" : "\\u2029";
      i += 2;
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string escape_html_text(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 16);
  for (char c : text) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

// JavaScript can round wide integers and serialize floats with different digits.
// Keep the report's decimal text for numeric values that need it.
bool needs_exact_text(const nlohmann::json& v) {
  constexpr int64_t max_safe = 9007199254740991LL;
  if (v.is_structured()) return std::any_of(v.begin(), v.end(), needs_exact_text);
  if (v.is_number_unsigned()) return v.get<uint64_t>() > static_cast<uint64_t>(max_safe);
  if (v.is_number_integer()) return v.get<int64_t>() < -max_safe || v.get<int64_t>() > max_safe;
  return IsJsonNumber(v);
}

} // namespace

std::string HtmlReportGenerator::Render(const DiffReport& report) {
  auto data = DiffReportToJson(report);
  for (auto& rec : data["records"]) {
    for (const char* key : {"baseline_json", "candidate_json"}) {
      if (needs_exact_text(rec[key])) rec[std::string(key) + "_text"] = DumpExactJson(rec[key], 2);
    }
  }
  const auto policy = report.metadata.find("comparison_policy");
  if (policy != report.metadata.end() && policy->is_object()) {
    for (const char* key : {"chunk_size", "max_records_in_report"}) {
      if (const auto value = policy->find(key); value != policy->end() && needs_exact_text(*value)) {
        data["comparison_policy_text"][key] = DumpExactJson(*value);
      }
    }
  }
  const std::string embedded_json = escape_json_for_script_tag(DumpExactJson(data));
  const std::string title_suffix = report.case_id.empty() ? report.mode : report.case_id;
  const std::string safe_title = escape_html_text(
      "ReplayDelta Report - " + std::string(to_string(report.verdict)) +
      (title_suffix.empty() ? "" : (" (" + title_suffix + ")")));

  std::ostringstream html;
  html << R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>)HTML" << safe_title << R"HTML(</title>
<style>
:root {
  --bg: #0f172a;
  --surface: #1e293b;
  --surface2: #162032;
  --border: #334155;
  --text: #e2e8f0;
  --muted: #94a3b8;
  --accent: #38bdf8;
  --match: #22c55e;
  --diff: #f59e0b;
  --viol: #ef4444;
  --blocked: #a855f7;
  --err: #64748b;
  --mono: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, "Liberation Mono", monospace;
  --sans: system-ui, -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
}
* { box-sizing: border-box; }
body {
  margin: 0;
  background: var(--bg);
  color: var(--text);
  font-family: var(--sans);
  line-height: 1.5;
}
.wrap { max-width: 1280px; margin: 0 auto; padding: 24px 20px 64px; }
header {
  display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between;
  gap: 16px; padding-bottom: 18px; border-bottom: 1px solid var(--border);
}
.brand { display: flex; align-items: center; gap: 12px; }
.brand h1 { margin: 0; font-size: 20px; font-weight: 700; letter-spacing: -0.01em; }
.meta-pill {
  font-family: var(--mono); font-size: 12px; color: var(--muted);
  background: var(--surface); border: 1px solid var(--border);
  padding: 3px 8px; border-radius: 6px;
}
.verdict {
  font-family: var(--mono); font-weight: 700; font-size: 14px;
  padding: 6px 14px; border-radius: 999px; letter-spacing: 0.04em;
}
.v-MATCH { background: rgba(34,197,94,.16); color: #86efac; border: 1px solid rgba(34,197,94,.45); }
.v-DIFF { background: rgba(245,158,11,.16); color: #fcd34d; border: 1px solid rgba(245,158,11,.45); }
.v-RULE_VIOLATION { background: rgba(239,68,68,.18); color: #fca5a5; border: 1px solid rgba(239,68,68,.5); }
.v-NOT_COMPARABLE { background: rgba(168,85,247,.18); color: #d8b4fe; border: 1px solid rgba(168,85,247,.5); }
.v-ERROR { background: rgba(100,116,139,.25); color: #cbd5e1; border: 1px solid rgba(148,163,184,.4); }
.actions { display: flex; flex-wrap: wrap; gap: 8px; }
button {
  background: var(--surface); color: var(--text); border: 1px solid var(--border);
  border-radius: 8px; padding: 7px 12px; font-size: 13px; cursor: pointer;
  transition: border-color .15s, background .15s;
}
button:hover { border-color: var(--accent); background: #26354d; }
button.active { background: rgba(56,189,248,.16); border-color: var(--accent); color: #7dd3fc; }
.banner {
  margin-top: 16px; padding: 14px 16px; border-radius: 10px;
  background: var(--surface); border: 1px solid var(--border);
}
.banner-warn { border-color: rgba(168,85,247,.55); background: rgba(168,85,247,.08); }
.banner-red { border-color: rgba(239,68,68,.55); background: rgba(239,68,68,.08); }
.banner-green { border-color: rgba(34,197,94,.45); background: rgba(34,197,94,.08); }
.kpi-grid {
  display: grid; grid-template-columns: repeat(auto-fit, minmax(175px, 1fr));
  gap: 12px; margin-top: 16px;
}
.kpi {
  background: var(--surface); border: 1px solid var(--border); border-radius: 10px;
  padding: 12px 14px;
}
.kpi .label { font-size: 12px; color: var(--muted); text-transform: uppercase; letter-spacing: 0.05em; }
.kpi .val { font-family: var(--mono); font-size: 22px; font-weight: 700; margin-top: 4px; }
.kpi .sub { font-family: var(--mono); font-size: 11px; color: var(--muted); margin-top: 2px; word-break: break-all; }
.section { margin-top: 24px; }
.section h2 { font-size: 15px; margin: 0 0 10px; color: #f8fafc; display: flex; align-items: center; gap: 8px; }
.toolbar {
  display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between;
  gap: 10px; margin-bottom: 12px;
}
.filters { display: flex; flex-wrap: wrap; gap: 6px; }
input[type="search"] {
  background: var(--surface); color: var(--text); border: 1px solid var(--border);
  border-radius: 8px; padding: 7px 12px; font-size: 13px; min-width: 260px;
}
input[type="search"]:focus { outline: none; border-color: var(--accent); }
table { width: 100%; border-collapse: collapse; font-size: 13px; }
th, td { padding: 9px 10px; border-bottom: 1px solid var(--border); text-align: left; vertical-align: top; }
th { color: var(--muted); font-weight: 600; font-size: 12px; text-transform: uppercase; letter-spacing: 0.04em; background: var(--surface2); }
.card { background: var(--surface); border: 1px solid var(--border); border-radius: 10px; overflow: hidden; }
.mono { font-family: var(--mono); }
.badge {
  display: inline-block; font-family: var(--mono); font-size: 11px; font-weight: 600;
  padding: 2px 7px; border-radius: 5px;
}
.st-match { background: rgba(34,197,94,.14); color: #86efac; }
.st-diff { background: rgba(245,158,11,.18); color: #fcd34d; }
.st-violation { background: rgba(239,68,68,.2); color: #fca5a5; }
.st-input_mismatch, .st-missing_candidate, .st-missing_baseline { background: rgba(168,85,247,.2); color: #d8b4fe; }
.fdiff-list { display: flex; flex-direction: column; gap: 6px; }
.fdiff-item {
  background: var(--surface2); border: 1px solid var(--border); border-radius: 6px;
  padding: 6px 9px; font-family: var(--mono); font-size: 12px;
}
.fdiff-item.input-flag { border-left: 3px solid var(--blocked); }
.fdiff-item.out-flag { border-left: 3px solid var(--diff); }
.val-b { color: #93c5fd; }
.val-c { color: #fdba74; }
.val-d { color: #fca5a5; font-weight: 600; }
.drawer {
  margin-top: 8px; padding-top: 8px; border-top: 1px dashed var(--border);
  display: grid; grid-template-columns: 1fr 1fr; gap: 10px;
}
@media (max-width: 820px) { .drawer { grid-template-columns: 1fr; } }
details.raw-details { margin-top: 6px; }
details.raw-details > summary {
  display: inline-block; list-style: none; cursor: pointer;
  background: var(--surface); color: var(--text); border: 1px solid var(--border);
  border-radius: 6px; padding: 3px 8px; font-size: 11px; user-select: none;
}
details.raw-details > summary::-webkit-details-marker { display: none; }
details.raw-details > summary:hover { border-color: var(--accent); background: #26354d; }
.meta-grid {
  display: grid; grid-template-columns: repeat(auto-fit, minmax(220px, 1fr));
  gap: 10px; padding: 14px;
}
.meta-item {
  background: var(--surface2); border: 1px solid var(--border); border-radius: 8px;
  padding: 9px 11px;
}
.meta-item .k { font-size: 11px; color: var(--muted); text-transform: uppercase; letter-spacing: 0.04em; }
.meta-item .v { font-family: var(--mono); font-size: 12.5px; margin-top: 3px; word-break: break-word; }
.meta-note {
  margin: 0 14px 14px; padding: 10px 12px; border-radius: 8px; font-size: 12.5px;
  background: rgba(56,189,248,.08); border: 1px solid rgba(56,189,248,.35);
}
pre {
  margin: 0; padding: 10px; background: #0b1220; border: 1px solid var(--border);
  border-radius: 6px; font-family: var(--mono); font-size: 11.5px; overflow-x: auto;
  max-height: 280px; white-space: pre-wrap; word-break: break-word;
}
.chunk-strip { display: flex; flex-wrap: wrap; gap: 6px; padding: 12px; }
.chunk-box {
  font-family: var(--mono); font-size: 11px; padding: 5px 8px; border-radius: 6px;
  border: 1px solid var(--border);
}
.chunk-ok { background: rgba(34,197,94,.12); color: #86efac; }
.chunk-bad { background: rgba(245,158,11,.2); color: #fcd34d; border-color: rgba(245,158,11,.55); }
.highlight-pulse { outline: 2px solid var(--accent); outline-offset: -2px; }
.muted { color: var(--muted); }
</style>
</head>
<body>
<div class="wrap">
  <header>
    <div class="brand">
      <h1>ReplayDelta</h1>
      <span id="rd-version" class="meta-pill"></span>
      <span id="rd-mode" class="meta-pill"></span>
      <span id="rd-verdict" class="verdict"></span>
    </div>
    <div class="actions">
      <button id="btn-first-diff" type="button">Jump to First Diff</button>
      <button id="btn-first-viol" type="button">Jump to First Violation</button>
      <button id="btn-toggle-all" type="button">Toggle Raw JSON</button>
    </div>
  </header>

  <div id="summary-banner" class="banner"></div>
  <div id="blockers-banner" class="banner banner-warn" style="display:none"></div>
  <div id="reduction-banner" class="banner banner-green" style="display:none"></div>

  <div id="kpi-grid" class="kpi-grid"></div>

  <div id="metadata-section" class="section" style="display:none">
    <h2>Domain Metadata</h2>
    <div id="metadata-card" class="card"></div>
  </div>

  <div id="chunk-section" class="section" style="display:none">
    <h2>Chunk Digest Localization</h2>
    <div class="card"><div id="chunk-strip" class="chunk-strip"></div></div>
  </div>

  <div id="violations-section" class="section" style="display:none">
    <h2>Independent Rule Violations</h2>
    <div class="card">
      <table>
        <thead>
          <tr><th>Side</th><th>Rule</th><th>Kind</th><th>Record</th><th>Field</th><th>Detail</th></tr>
        </thead>
        <tbody id="violations-body"></tbody>
      </table>
    </div>
  </div>

  <div class="section">
    <h2>Record Timeline</h2>
    <div class="toolbar">
      <div class="filters" id="filter-bar">
        <button type="button" class="active" data-filter="all">All</button>
        <button type="button" data-filter="diff">Diffs</button>
        <button type="button" data-filter="violation">Violations</button>
        <button type="button" data-filter="match">Matched</button>
      </div>
      <input id="search-input" type="search" placeholder="Filter by key, field, or value...">
    </div>
    <div class="card">
      <table>
        <thead>
          <tr>
            <th style="width:70px">#</th>
            <th style="width:150px">Key</th>
            <th style="width:130px">Status</th>
            <th>Field Differences &amp; Raw Inspection</th>
          </tr>
        </thead>
        <tbody id="records-body"></tbody>
      </table>
    </div>
  </div>
</div>

<script id="rd-data" type="application/json">)HTML" << embedded_json << R"HTML(</script>
<script>
(function() {
  const data = JSON.parse(document.getElementById('rd-data').textContent);

  function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  }

  document.getElementById('rd-version').textContent = data.tool_version ? 'v' + data.tool_version : 'unknown';
  document.getElementById('rd-mode').textContent = data.mode + (data.case_id ? ' / ' + data.case_id : '');
  const vBadge = document.getElementById('rd-verdict');
  vBadge.textContent = data.verdict + ' (exit ' + data.exit_code + ')';
  vBadge.classList.add('v-' + data.verdict);

  const sumEl = document.getElementById('summary-banner');
  sumEl.appendChild(el('div', '', data.summary || ''));
  const srcLine = el('div', 'muted mono', '');
  srcLine.style.fontSize = '12px';
  srcLine.style.marginTop = '6px';
  srcLine.textContent = 'Baseline: ' + (data.baseline && data.baseline.label || '-') +
    '  |  Candidate: ' + (data.candidate && data.candidate.label || '-');
  sumEl.appendChild(srcLine);

  if ((data.baseline && data.baseline.command) || (data.candidate && data.candidate.command)) {
    const cmdLine = el('div', 'muted mono', '');
    cmdLine.style.fontSize = '11.5px';
    cmdLine.style.marginTop = '4px';
    cmdLine.textContent = 'Commands: B=' + (data.baseline && data.baseline.command || '-') +
      '  |  C=' + (data.candidate && data.candidate.command || '-');
    sumEl.appendChild(cmdLine);
  }

  if (data.records_truncated) {
    const truncLine = el('div', 'muted mono', '');
    truncLine.style.fontSize = '11.5px';
    truncLine.style.marginTop = '4px';
    truncLine.textContent = 'Note: Record timeline truncated to ' + (data.records ? data.records.length : 0) +
      ' of ' + (data.aligned_record_count || 0) + ' records (all non-matching records prioritized).';
    sumEl.appendChild(truncLine);
  }

  if (Array.isArray(data.not_comparable_reasons) && data.not_comparable_reasons.length > 0) {
    const b = document.getElementById('blockers-banner');
    b.style.display = 'block';
    b.appendChild(el('strong', '', 'Comparability Blockers: '));
    b.appendChild(el('span', 'mono', data.not_comparable_reasons.join(' ; ')));
  }

  if (data.reduction) {
    const r = data.reduction;
    const rb = document.getElementById('reduction-banner');
    rb.style.display = 'block';
    rb.appendChild(el('strong', '', 'Runnable Trace Reduction: '));
    rb.appendChild(el('span', 'mono',
      r.original_record_count + ' -> ' + r.reduced_record_count + ' records (' +
      r.evaluations + ' evaluations, verified=' + (r.reduced_verified ? 'yes' : 'no') + ')' +
      (r.reduced_output_path ? ' -> ' + r.reduced_output_path : '')));
  }

  const kpis = [
    { label: 'Aligned Records', val: data.aligned_record_count || 0, sub: 'B=' + (data.baseline ? data.baseline.record_count : 0) + ' / C=' + (data.candidate ? data.candidate.record_count : 0) },
    { label: 'Diff Records', val: data.total_diff_records || 0, sub: (data.total_field_diffs || 0) + ' field diffs' },
    { label: 'Rule Violations', val: (data.violations || []).length, sub: 'checked independently' },
    { label: 'Timing (ms)', val: ((data.baseline && data.baseline.duration_ms ? data.baseline.duration_ms.toFixed(1) : '0.0') + ' / ' + (data.candidate && data.candidate.duration_ms ? data.candidate.duration_ms.toFixed(1) : '0.0')), sub: 'baseline / candidate' }
  ];
  const kpiGrid = document.getElementById('kpi-grid');
  kpis.forEach(function(k) {
    const card = el('div', 'kpi');
    card.appendChild(el('div', 'label', k.label));
    card.appendChild(el('div', 'val', k.val));
    card.appendChild(el('div', 'sub', k.sub));
    kpiGrid.appendChild(card);
  });

  function formatMetaValue(v) {
    if (v === null || v === undefined) return 'null';
    if (typeof v === 'string' || typeof v === 'number' || typeof v === 'boolean') return String(v);
    if (Array.isArray(v)) {
      if (v.length === 0) return '[]';
      if (v.every(function(x) { return typeof x !== 'object' || x === null; })) {
        return v.map(String).join(', ');
      }
    }
    return JSON.stringify(v);
  }

  function addMetaItem(grid, label, value) {
    const item = el('div', 'meta-item');
    item.appendChild(el('div', 'k', label));
    item.appendChild(el('div', 'v', formatMetaValue(value)));
    grid.appendChild(item);
  }

  if (data.metadata && typeof data.metadata === 'object' && !Array.isArray(data.metadata)) {
    const metaKeys = Object.keys(data.metadata);
    if (metaKeys.length > 0) {
      document.getElementById('metadata-section').style.display = 'block';
      const metaCard = document.getElementById('metadata-card');
      const grid = el('div', 'meta-grid');
      const handled = {};

      if (data.metadata.comparison_policy) {
        handled.comparison_policy = true;
        const p = data.metadata.comparison_policy;
        const limits = data.comparison_policy_text || {};
        addMetaItem(grid, 'Alignment', p.key ? 'Key: ' + p.key : 'Position');
        addMetaItem(grid, 'Inputs (' + p.input_mode + ')', p.input_fields);
        addMetaItem(grid, 'Ignored fields', p.ignore_fields);
        addMetaItem(grid, 'Absolute / relative tolerance', (p.abs_tol || '0') + ' / ' + (p.rel_tol || '0'));
        addMetaItem(grid, 'Field tolerances (absolute)', p.field_abs_tols);
        addMetaItem(grid, 'Field tolerances (relative)', p.field_rel_tols);
        addMetaItem(grid, 'End marker required', p.require_end_marker);
        addMetaItem(grid, 'Chunk size', limits.chunk_size || p.chunk_size || 'off');
        addMetaItem(grid, 'Record limit', limits.max_records_in_report || p.max_records_in_report);
        addMetaItem(grid, 'Rules (' + p.rule_count + ') SHA-256', p.rules_sha256 || 'none');
      }

      if (data.metadata.genesis && typeof data.metadata.genesis === 'object') {
        handled.genesis = true;
        const g = data.metadata.genesis;
        addMetaItem(grid, 'Genesis Revisions', 'rev ' + g.baseline_revision + ' -> rev ' + g.candidate_revision);
        addMetaItem(grid, 'Solver Status', (g.baseline_status || '-') + ' / ' + (g.candidate_status || '-'));
        const baseEnv = (g.backend || '-') + ' | ' + (g.clock || '-');
        const candEnv = (g.candidate_backend || g.backend || '-') + ' | ' + (g.candidate_clock || g.clock || '-');
        addMetaItem(grid, 'Backend / Clock', baseEnv === candEnv ? baseEnv : baseEnv + ' -> ' + candEnv);
        addMetaItem(grid, 'Declared --vary', Array.isArray(g.declared_vary) && g.declared_vary.length ? g.declared_vary : ['(none)']);
        addMetaItem(grid, 'Observed Varied', Array.isArray(g.observed_varied_params) && g.observed_varied_params.length ? g.observed_varied_params : ['(none)']);
        addMetaItem(grid, 'Confounded Params', Array.isArray(g.confounded_params) && g.confounded_params.length ? g.confounded_params : ['0']);
      }

      if (data.metadata.orderbook && typeof data.metadata.orderbook === 'object') {
        handled.orderbook = true;
        const ob = data.metadata.orderbook;
        addMetaItem(grid, 'OrderBook Attribution', ob.attribution_status || '-');
        addMetaItem(grid, 'Comparability / Queue', (ob.comparability_verdict || '-') + ' | ' + (ob.queue_order_status || '-'));
        addMetaItem(grid, 'Engines', (ob.baseline_engine || '-') + ' vs ' + (ob.candidate_engine || '-'));
        addMetaItem(grid, 'Rules', (ob.baseline_rule || '-') + ' vs ' + (ob.candidate_rule || '-'));
        addMetaItem(grid, 'Fault Profiles', (ob.baseline_fault_profile || 'none') + ' vs ' + (ob.candidate_fault_profile || 'none'));
        ['orderbook_attribution_status', 'comparability_verdict', 'queue_order_status',
         'baseline_engine', 'candidate_engine', 'baseline_rule', 'candidate_rule',
         'baseline_fault_profile', 'candidate_fault_profile',
         'baseline_accounting_count', 'candidate_accounting_count'].forEach(function(k) { handled[k] = true; });
      }

      if (data.metadata.recovery && typeof data.metadata.recovery === 'object') {
        handled.recovery = true;
        const r = data.metadata.recovery;
        addMetaItem(grid, 'SQLite Version', r.sqlite_lib_version || '-');
        addMetaItem(grid, 'Recovery Checks Passed', r.all_checks_passed ? 'yes' : 'no');
        addMetaItem(grid, 'Checkpoint / Suffix Replay', 'seq=' + r.after_commit_checkpoint_seq + ' (+' + r.after_commit_replayed_suffix + ' suffix)');
        addMetaItem(grid, 'Integrity Checks', (r.before_integrity || '-') + ' / ' + (r.after_integrity || '-'));
        addMetaItem(grid, 'Idempotency & Conflict', 'reuse=' + r.retry_after_advance_reused + ', conflict_rejected=' + r.payload_conflict_rejected);
      }

      metaKeys.forEach(function(k) {
        if (!handled[k]) {
          addMetaItem(grid, k, data.metadata[k]);
        }
      });

      if (grid.children.length > 0) {
        metaCard.appendChild(grid);
      }

      if (data.metadata.orderbook && data.metadata.orderbook.exploration_boundary_note) {
        const note = el('div', 'meta-note');
        note.appendChild(el('strong', '', 'Exploration Scope Boundary: '));
        note.appendChild(el('span', '', data.metadata.orderbook.exploration_boundary_note));
        metaCard.appendChild(note);
      }
)HTML";
  html << R"HTML(
      if (data.metadata.genesis && Array.isArray(data.metadata.genesis.parameter_diffs) &&
          data.metadata.genesis.parameter_diffs.length > 0) {
        const tbl = el('table');
        const thead = el('thead');
        const htr = el('tr');
        ['Parameter Path', 'Baseline', 'Candidate', 'Declared --vary'].forEach(function(h) {
          htr.appendChild(el('th', '', h));
        });
        thead.appendChild(htr);
        tbl.appendChild(thead);
        const tb = el('tbody');
        data.metadata.genesis.parameter_diffs.forEach(function(pd) {
          const tr = el('tr');
          tr.appendChild(el('td', 'mono', pd.path));
          tr.appendChild(el('td', 'mono val-b', pd.baseline));
          tr.appendChild(el('td', 'mono val-c', pd.candidate));
          const st = el('td');
          st.appendChild(el('span', 'badge ' + (pd.declared_varied ? 'st-match' : 'st-violation'),
            pd.declared_varied ? 'varied' : 'confounded'));
          tr.appendChild(st);
          tb.appendChild(tr);
        });
        tbl.appendChild(tb);
        metaCard.appendChild(tbl);
      }
    }
  }

  if (data.chunk_summary && Array.isArray(data.chunk_summary.chunks) && data.chunk_summary.chunks.length > 0) {
    document.getElementById('chunk-section').style.display = 'block';
    const strip = document.getElementById('chunk-strip');
    data.chunk_summary.chunks.forEach(function(c) {
      const box = el('div', 'chunk-box ' + (c.matched ? 'chunk-ok' : 'chunk-bad'),
        'Chunk #' + c.chunk_index + ' [' + c.start_record + '..' + c.end_record + '] ' + (c.matched ? 'OK' : 'DIFF'));
      box.title = 'Baseline: ' + c.baseline_sha256 + '\nCandidate: ' + c.candidate_sha256;
      strip.appendChild(box);
    });
  }

  const violations = Array.isArray(data.violations) ? data.violations : [];
  if (violations.length > 0) {
    document.getElementById('violations-section').style.display = 'block';
    const vBody = document.getElementById('violations-body');
    violations.forEach(function(v, idx) {
      const tr = el('tr');
      if (idx === 0) tr.id = 'first-violation-row';
      tr.appendChild(el('td', 'mono', v.side));
      tr.appendChild(el('td', 'mono', v.rule_id));
      tr.appendChild(el('td', 'mono', v.rule_kind));
      tr.appendChild(el('td', 'mono', '#' + v.record_index + (v.key ? ' (' + v.key + ')' : '')));
      tr.appendChild(el('td', 'mono', v.field));
      tr.appendChild(el('td', '', v.message));
      vBody.appendChild(tr);
    });
  }

  const records = Array.isArray(data.records) ? data.records : [];
  const violationsByBaselineLine = new Set();
  const violationsByCandidateLine = new Set();
  const violationsWithoutLine = new Set();
  violations.forEach(function(v) {
    if (v.line_no > 0 && v.side === 'baseline') {
      violationsByBaselineLine.add(v.line_no);
    } else if (v.line_no > 0 && v.side === 'candidate') {
      violationsByCandidateLine.add(v.line_no);
    } else if (typeof v.record_index === 'number') {
      violationsWithoutLine.add(v.record_index);
    }
  });

  // Precompute lowercase searchable text once on load (avoids repeated JSON.stringify per keystroke).
  const searchIndex = records.map(function(rec) {
    const parts = [String(rec.record_index || ''), String(rec.key || ''), String(rec.status || '')];
    if (Array.isArray(rec.field_diffs)) {
      rec.field_diffs.forEach(function(fd) {
        parts.push(fd.field_path || '', fd.baseline_value || '', fd.candidate_value || '');
      });
    }
    if (rec.baseline_json !== undefined && rec.baseline_json !== null) {
      parts.push(rec.baseline_json_text || JSON.stringify(rec.baseline_json));
    }
    if (rec.candidate_json !== undefined && rec.candidate_json !== null) {
      parts.push(rec.candidate_json_text || JSON.stringify(rec.candidate_json));
    }
    return parts.join(' ').toLowerCase();
  });

  function populateDrawer(drawer, rec) {
    if (drawer.dataset.populated === '1') return;
    drawer.dataset.populated = '1';
    const left = el('div');
    left.appendChild(el('div', 'muted mono', 'Baseline (line ' + (rec.baseline_line || '-') + ')'));
    left.appendChild(el('pre', '', rec.baseline_json_text || JSON.stringify(rec.baseline_json, null, 2)));
    const right = el('div');
    right.appendChild(el('div', 'muted mono', 'Candidate (line ' + (rec.candidate_line || '-') + ')'));
    right.appendChild(el('pre', '', rec.candidate_json_text || JSON.stringify(rec.candidate_json, null, 2)));
    drawer.appendChild(left);
    drawer.appendChild(right);
  }

  let activeFilter = 'all';
  let searchText = '';
  let allExpanded = false;

  function renderRecords() {
    const tbody = document.getElementById('records-body');
    tbody.textContent = '';
    const q = searchText.trim().toLowerCase();
    let firstDiffAssigned = false;

    records.forEach(function(rec, recIdx) {
      const hasFieldDiffs = Array.isArray(rec.field_diffs) && rec.field_diffs.length > 0;
      const isDiffRec = hasFieldDiffs || rec.status === 'diff' || rec.status === 'input_mismatch' ||
          rec.status === 'missing_candidate' || rec.status === 'missing_baseline';
      const hasViolation = rec.status === 'violation' ||
          (Array.isArray(rec.violations) && rec.violations.length > 0) ||
          violationsByBaselineLine.has(rec.baseline_line) ||
          violationsByCandidateLine.has(rec.candidate_line) ||
          violationsWithoutLine.has(rec.record_index);

      if (activeFilter === 'diff' && !isDiffRec) return;
      if (activeFilter === 'violation' && !hasViolation) return;
      if (activeFilter === 'match' && rec.status !== 'match') return;

      if (q && searchIndex[recIdx].indexOf(q) === -1) return;

      const tr = el('tr');
      if (!firstDiffAssigned && isDiffRec) {
        tr.id = 'first-diff-row';
        firstDiffAssigned = true;
      }

      tr.appendChild(el('td', 'mono', rec.record_index));
      tr.appendChild(el('td', 'mono', rec.key || ('#' + rec.record_index)));

      const stTd = el('td');
      stTd.appendChild(el('span', 'badge st-' + rec.status, rec.status));
      tr.appendChild(stTd);

      const detailTd = el('td');
      const diffs = Array.isArray(rec.field_diffs) ? rec.field_diffs : [];
      if (diffs.length > 0) {
        const list = el('div', 'fdiff-list');
        diffs.forEach(function(fd) {
          const item = el('div', 'fdiff-item ' + (fd.is_input_field ? 'input-flag' : 'out-flag'));
          item.appendChild(el('span', '', (fd.is_input_field ? '[INPUT] ' : '') + fd.field_path + ': '));
          item.appendChild(el('span', 'val-b', fd.baseline_value));
          item.appendChild(el('span', 'muted', ' -> '));
          item.appendChild(el('span', 'val-c', fd.candidate_value));
          if (fd.abs_diff) {
            item.appendChild(el('span', 'val-d', '  |d|=' + fd.abs_diff + ' (' + (fd.tolerance || 'exact') + ')'));
          }
          list.appendChild(item);
        });
        detailTd.appendChild(list);
      } else {
        detailTd.appendChild(el('span', 'muted', rec.status === 'match' ? 'Identical within tolerance' : rec.status));
      }

      const details = el('details', 'raw-details');
      const summary = el('summary', '', allExpanded ? 'Hide Raw JSON' : 'Inspect Raw JSON');
      const drawer = el('div', 'drawer');
      details.appendChild(summary);
      details.appendChild(drawer);
      if (allExpanded) {
        details.open = true;
        populateDrawer(drawer, rec);
      }
      details.addEventListener('toggle', function() {
        summary.textContent = details.open ? 'Hide Raw JSON' : 'Inspect Raw JSON';
        if (details.open) {
          populateDrawer(drawer, rec);
        }
      });

      detailTd.appendChild(details);
      tr.appendChild(detailTd);
      tbody.appendChild(tr);
    });

    if (tbody.children.length === 0) {
      const tr = el('tr');
      const td = el('td', 'muted', 'No records match the current filter.');
      td.colSpan = 4;
      tr.appendChild(td);
      tbody.appendChild(tr);
    }
  }

  document.querySelectorAll('#filter-bar button').forEach(function(btn) {
    btn.addEventListener('click', function() {
      document.querySelectorAll('#filter-bar button').forEach(function(b) { b.classList.remove('active'); });
      btn.classList.add('active');
      activeFilter = btn.getAttribute('data-filter');
      renderRecords();
    });
  });

  let searchTimer = null;
  document.getElementById('search-input').addEventListener('input', function(e) {
    searchText = e.target.value;
    if (searchTimer !== null) clearTimeout(searchTimer);
    searchTimer = setTimeout(function() {
      searchTimer = null;
      renderRecords();
    }, 150);
  });

  document.getElementById('btn-toggle-all').addEventListener('click', function() {
    allExpanded = !allExpanded;
    renderRecords();
  });

  function scrollToId(id) {
    const target = document.getElementById(id);
    if (!target) return;
    target.scrollIntoView({ behavior: 'smooth', block: 'center' });
    target.classList.add('highlight-pulse');
    setTimeout(function() { target.classList.remove('highlight-pulse'); }, 1600);
  }

  function setFilterUI(filterName) {
    activeFilter = filterName;
    document.querySelectorAll('#filter-bar button').forEach(function(b) {
      b.classList.toggle('active', b.getAttribute('data-filter') === filterName);
    });
  }

  document.getElementById('btn-first-diff').addEventListener('click', function() {
    let target = document.getElementById('first-diff-row');
    if (!target) {
      if (searchText.trim() !== '') {
        searchText = '';
        document.getElementById('search-input').value = '';
      }
      setFilterUI('all');
      renderRecords();
    }
    scrollToId('first-diff-row');
  });

  document.getElementById('btn-first-viol').addEventListener('click', function() {
    scrollToId('first-violation-row');
  });

  renderRecords();
})();
</script>
</body>
</html>
)HTML";
  return html.str();
}

bool HtmlReportGenerator::WriteToFile(const DiffReport& report,
                                      const std::filesystem::path& path,
                                      std::string& error) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      error = "Failed creating directory for '" + PathToUtf8(path) + "': " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "Failed opening HTML report for write: " + PathToUtf8(path);
    return false;
  }
  const std::string html = Render(report);
  out.write(html.data(), static_cast<std::streamsize>(html.size()));
  out.flush();
  if (!out.good()) {
    error = "Failed writing HTML report: " + PathToUtf8(path);
    return false;
  }
  return true;
}

} // namespace replaydelta::core
