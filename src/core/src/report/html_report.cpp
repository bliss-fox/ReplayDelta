#include "replaydelta/core/report/html_report.hpp"

#include "replaydelta/core/util/utf8_path.hpp"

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

} // namespace

std::string HtmlReportGenerator::Render(const DiffReport& report) {
  const std::string embedded_json = escape_json_for_script_tag(DiffReportToJson(report).dump());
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
  display: none; margin-top: 8px; padding-top: 8px; border-top: 1px dashed var(--border);
}
.drawer.open { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; }
@media (max-width: 820px) { .drawer.open { grid-template-columns: 1fr; } }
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

  document.getElementById('rd-version').textContent = 'v' + (data.tool_version || '0.7.0');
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
  let activeFilter = 'all';
  let searchText = '';
  let allExpanded = false;

  function renderRecords() {
    const tbody = document.getElementById('records-body');
    tbody.textContent = '';
    const q = searchText.trim().toLowerCase();
    let firstDiffAssigned = false;

    records.forEach(function(rec) {
      const hasFieldDiffs = Array.isArray(rec.field_diffs) && rec.field_diffs.length > 0;
      const isDiffRec = hasFieldDiffs || rec.status === 'diff' || rec.status === 'input_mismatch' ||
          rec.status === 'missing_candidate' || rec.status === 'missing_baseline';

      if (activeFilter === 'diff' && !isDiffRec) return;
      if (activeFilter === 'violation' && rec.status !== 'violation') return;
      if (activeFilter === 'match' && rec.status !== 'match') return;

      if (q) {
        const hay = (String(rec.key) + ' ' + JSON.stringify(rec.field_diffs || []) + ' ' +
          JSON.stringify(rec.baseline_json || '') + ' ' + JSON.stringify(rec.candidate_json || '')).toLowerCase();
        if (hay.indexOf(q) === -1) return;
      }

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

      const toggleBtn = el('button', '', allExpanded ? 'Hide Raw JSON' : 'Inspect Raw JSON');
      toggleBtn.type = 'button';
      toggleBtn.style.marginTop = '6px';
      toggleBtn.style.fontSize = '11px';
      toggleBtn.style.padding = '3px 8px';

      const drawer = el('div', 'drawer' + (allExpanded ? ' open' : ''));
      const left = el('div');
      left.appendChild(el('div', 'muted mono', 'Baseline (line ' + (rec.baseline_line || '-') + ')'));
      left.appendChild(el('pre', '', JSON.stringify(rec.baseline_json, null, 2)));
      const right = el('div');
      right.appendChild(el('div', 'muted mono', 'Candidate (line ' + (rec.candidate_line || '-') + ')'));
      right.appendChild(el('pre', '', JSON.stringify(rec.candidate_json, null, 2)));
      drawer.appendChild(left);
      drawer.appendChild(right);

      toggleBtn.addEventListener('click', function() {
        const open = drawer.classList.toggle('open');
        toggleBtn.textContent = open ? 'Hide Raw JSON' : 'Inspect Raw JSON';
      });

      detailTd.appendChild(el('div')).appendChild(toggleBtn);
      detailTd.appendChild(drawer);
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

  document.getElementById('search-input').addEventListener('input', function(e) {
    searchText = e.target.value;
    renderRecords();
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
