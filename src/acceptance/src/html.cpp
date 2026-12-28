#include "replaydelta/acceptance/verify.hpp"

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <string>
#include <utility>

namespace replaydelta::acceptance {
namespace {

// Keep the portable view independent of any future raw evidence fields.
using Json = nlohmann::json;

Json pick(const Json& source, std::initializer_list<const char*> fields) {
  Json selected = Json::object();
  for (const char* key : fields) {
    if (source.contains(key)) selected[key] = source.at(key);
  }
  return selected;
}

Json side_view(const Json& side) {
  if (side.is_null()) return nullptr;
  Json result = pick(side, {"status", "issues"});
  auto& checks = result["checks"] = Json::array();
  for (const auto& check : side.at("checks")) {
    auto row = pick(check, {"id", "status", "reason"});
    if (check.contains("difference")) {
      row["difference"] = pick(check.at("difference"), {"kind","first_index","expected_size","observed_size"});
    }
    checks.push_back(std::move(row));
  }
  return result;
}

std::string view_data(const Json& report) {
  Json data = pick(report, {"schema_version", "tool_version", "git_commit", "verdict", "exit_code",
                            "bundle", "pinned", "recorded_pin_only"});
  data["plan"] = pick(report.at("plan"), {"id", "revision", "profile", "sha256", "required"});
  for (const auto* key : {"baseline", "candidate"}) {
    const auto& run = report.at(key);
    data[key] = run.is_null() ? Json(nullptr) : pick(run, {"run_id", "sha256", "status", "issues", "received"});
  }
  auto& cases = data["cases"] = Json::array();
  if (report.contains("triage")) {
    data["triage"] = pick(report.at("triage"), {"review_required", "by_relation", "by_next_step"});
  }
  if (report.contains("routes")) {
    for (const auto& route : report.at("routes")) {
      auto entry = pick(route, {"business_id", "cases", "disposition", "both_decisions", "reasons", "next_step"});
      if (route.contains("branches")) {
        for (const auto& branch : route.at("branches")) {
          entry["branches"].push_back(pick(branch, {"case_id", "decision", "expected_effects",
                                                    "observed_effects", "baseline_effects"}));
        }
      }
      data["routes"].push_back(std::move(entry));
    }
  }
  for (const auto& c : report.at("cases")) {
    auto item = pick(c, {"id", "relation", "disposition"});
    item["candidate"] = side_view(c.at("candidate"));
    item["baseline"] = side_view(c.at("baseline"));
    cases.push_back(std::move(item));
  }

  // ASCII JSON also escapes the JS line separators U+2028 / U+2029.
  std::string escaped;
  for (const char ch : data.dump(-1, ' ', true, Json::error_handler_t::replace)) {
    switch (ch) {
      case '<': escaped += "\\u003c"; break;
      case '>': escaped += "\\u003e"; break;
      case '&': escaped += "\\u0026"; break;
      default: escaped += ch;
    }
  }
  return escaped;
}

constexpr char kPage[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<title>ReplayDelta · Acceptance review</title>
<style>
:root{--ink:#172b33;--muted:#516572;--line:#dce3e4;--accent:#00695f;--paper:#fff;
 --mono:ui-monospace,"Cascadia Mono","SFMono-Regular",Consolas,monospace}
*{box-sizing:border-box}
body{margin:0;color:var(--ink);background:#f5f7f7;font:14px/1.55 system-ui,"Microsoft YaHei",sans-serif;overflow-wrap:anywhere}
main,header{width:min(1176px,94%);margin:auto}
header,.flex,.tools,.pages,.tag{display:flex;align-items:center;gap:12px;flex-wrap:wrap}
header{padding:24px 0;justify-content:space-between}
.wordmark{display:flex;align-items:center;gap:9px;font-weight:760;font-size:18px;letter-spacing:-.6px}
.wordmark svg{width:30px;height:30px}
h1,h2,h3,p{margin:0}
h1{font-size:clamp(24px,3.4vw,36px);letter-spacing:-.8px;line-height:1.25}
h2{font-size:19px;letter-spacing:-.3px}
h3{font-size:14px}
.muted,footer{color:var(--muted)}
footer{padding:18px 0 36px;font-size:13px}
button,input,select{font:inherit;color:inherit;background:var(--paper);border:1px solid #b9c8cc;
 border-radius:7px;padding:8px 12px;min-width:0;max-width:100%;min-height:40px}
button,summary,select{cursor:pointer}
button:disabled{cursor:auto;opacity:.55}
button:not(:disabled):hover,select:hover,input:hover{border-color:var(--accent)}
:focus-visible{outline:3px solid #19747f;outline-offset:2px}
.panel{background:var(--paper);border:1px solid var(--line);border-radius:14px;box-shadow:0 2px 4px #142b3005}
#overview{padding:clamp(16px,3vw,32px)}
.eyebrow{color:var(--muted);font-weight:650;font-size:12px;text-transform:uppercase;letter-spacing:1px;margin-bottom:10px}
#explanation{margin-top:10px;max-width:78ch}
.identity{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,210px),1fr));
 gap:16px;margin:24px 0 18px;padding-top:18px;border-top:1px solid var(--line)}
.identity section{min-width:0}
.identity strong{font:600 15px/1.4 var(--mono)}
.identity .flex{gap:8px;margin-top:5px}
.identity small{display:block;color:var(--muted);margin-top:5px;font-size:13px}
.tag{display:inline-flex;gap:6px;font-weight:650;font-size:12px;border-radius:5px;line-height:1.5;
 padding:3px 8px;color:var(--tone);background:var(--tint);width:fit-content;max-width:100%}
.tag:before,.dot{content:"";display:inline-block;width:7px;height:7px;border-radius:50%;background:var(--tone);flex:none}
[data-tone=PASS]{--tone:#046551;--tint:#e0f4ed}
[data-tone=FAIL]{--tone:#a22727;--tint:#ffebea}
[data-tone=UNKNOWN]{--tone:#855100;--tint:#fff1cc}
[data-tone=CHANGED]{--tone:#6340a0;--tint:#f1ebfc}
.notice{border-left:3px solid #b67710;background:#fffaeb;padding:10px 14px;margin-bottom:12px}
ul{margin:4px 0 0;padding-left:20px}
#overview summary{color:var(--accent);font-weight:600;width:fit-content}
#routing{border-top:1px solid var(--line);padding-top:14px;margin-bottom:12px}
#routing .tools{padding:14px 0}
#routeList{border-block:1px solid var(--line);font-size:13px}
.route{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1.3fr) minmax(0,2fr);
 align-items:start;gap:12px;padding:12px 0;break-inside:avoid}
.route+.route{border-top:1px solid var(--line)}
.route button{display:block;border:none;padding:0;text-align:left;min-height:0;margin-top:6px;
 color:var(--accent);text-decoration:underline;text-underline-offset:3px;font:600 13px/1.6 var(--mono)}
.route p{margin:3px 0}
.route .tag{margin-right:6px}
#routePages{padding:10px 0;justify-content:space-between}
#changes{margin-bottom:12px}
#scope{margin:0 16px 12px;padding:8px 12px;background:#eff6f5}
dl{display:grid;grid-template-columns:minmax(116px,auto) 1fr;gap:8px 18px;font-size:13px;margin-bottom:0}
dt{color:var(--muted)}dd{margin:0;font-family:var(--mono)}
.section{padding:28px 0 14px;justify-content:space-between}
#filters{display:flex;gap:6px;flex-wrap:wrap}
#filters button{display:flex;align-items:center;gap:7px;border-color:transparent;background:transparent;padding:7px 10px}
#filters button[aria-pressed=true]{border-color:var(--ink);background:var(--paper)}
#filters button:not([aria-pressed=true]):hover{background:#e8edee}
#filters b{font-variant-numeric:tabular-nums}
.tools{padding:16px}
input[type=search]{flex:1 1 225px}select{flex:0 1 210px}
.row{display:grid;grid-template-columns:minmax(0,1.6fr) 1fr 1fr 1.1fr 1.15fr;align-items:center;gap:14px;padding:14px 18px}
.solo .row{grid-template-columns:minmax(0,1.5fr) 1fr 1.3fr}
.row>*{min-width:0}
.row.head{font-size:12px;font-weight:650;letter-spacing:.2px;background:#f2f6f6;padding-block:10px;color:var(--muted)}
#cases details{border-block-start:1px solid var(--line)}
#cases summary{list-style:none}
#cases summary::-webkit-details-marker{display:none}
#cases summary:hover,#cases details[open]>summary{background:#f1f8f7}
.caseid{display:flex;align-items:center;gap:12px;font:600 13px/1.5 var(--mono)}
.caseid:before{content:"";width:6px;height:6px;border:solid #49636c;border-width:0 2px 2px 0;transform:rotate(-45deg);flex:none}
.flag{font-size:12px;color:#a22727;font-weight:600}
details[open] .caseid:before{transform:rotate(45deg)}
.mobile{display:none}
.evidence{padding:16px 20px 22px;background:#f9fbfb;border-top:1px solid var(--line)}
.columns{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,360px),1fr));gap:20px;margin-top:14px}
.check{display:grid;grid-template-columns:minmax(0,1fr) auto;gap:4px 10px;border-top:1px solid var(--line);padding:9px 0}
.check p{grid-column:1/-1;font-size:13px}
.columns h3{margin-bottom:8px}
.pages{justify-content:space-between;padding:14px 18px;border-top:1px solid var(--line)}
#empty{text-align:center;padding:32px 16px}
[hidden]{display:none!important}
@media(max-width:820px){
 .route{grid-template-columns:1fr;gap:4px}
 .row,.solo .row{grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}
 .caseid{grid-column:1/-1}
 .mobile{display:block;font-size:12px;color:var(--muted);margin-bottom:4px}
 .row.head{display:none}
 .tools select{flex-grow:1}
 dl{display:block}dd{margin-bottom:8px}
 header{padding:14px 0}
}
@media print{
 body{background:white;font-size:11px}main,header{width:100%}
 #filters,.tools,button,#routePages{display:none!important}
 .route button{display:block!important;text-decoration:none}
 #cases details{break-inside:avoid}
 .pages{display:none}
 .row{padding:9px 6px}
}
</style>
</head>
<body>
<header>
 <div class="wordmark">
  <svg aria-hidden="true" viewBox="0 0 32 32" fill="none">
   <rect width="32" height="32" rx="8" fill="#123e42"/>
   <path d="M7 23L16 7L25 23H13" stroke="#83e1cd" stroke-width="2.5" stroke-linejoin="round"/>
   <circle cx="8" cy="23" r="2" fill="white"/>
  </svg>ReplayDelta
 </div>
 <div class="flex"><button id="language"></button><button id="print"></button></div>
</header>
<main>
 <noscript>Open report.json for all results. 请打开 report.json 查看全部结果。</noscript>
 <section class="panel" id="overview">
  <p class="eyebrow" id="topic"></p>
  <div class="flex"><h1 id="heading"></h1><div id="verdict"></div></div>
  <p id="explanation"></p>
  <div class="identity" id="identities"></div>
  <div id="issues"></div>
  <div class="flex" id="changes" hidden></div>
  <details id="routing" hidden>
   <summary id="routingTitle"></summary>
   <div class="tools"><input type="search" id="routeSearch"><select id="stepFilter"></select></div>
   <div id="routeList"></div>
   <div class="flex" id="routePages">
    <span class="muted" aria-live="polite" id="routeRange"></span>
    <div class="flex"><button id="routePrevious"></button><button id="routeNext"></button></div>
   </div>
  </details>
  <details id="provenance"><summary id="provenanceTitle"></summary><dl id="hashes"></dl></details>
 </section>
 <section aria-labelledby="listTitle">
  <div class="section flex">
   <h2 id="listTitle"></h2>
   <div id="filters" role="group"></div>
  </div>
  <div class="panel" id="review">
   <div class="tools">
    <input type="search" id="search">
    <select id="disposition"></select>
    <button id="reset"></button>
   </div>
   <p id="scope" hidden></p>
   <div class="row head" id="columns" aria-hidden="true"></div>
   <div id="cases"></div>
   <p class="muted" id="printScope" hidden></p>
   <p id="empty" hidden></p>
   <div class="pages">
    <span class="muted" aria-live="polite" id="range"></span>
    <div class="flex"><button id="previous"></button><button id="next"></button></div>
   </div>
  </div>
 </section>
 <footer id="note"></footer>
</main>
<script id="rd-data" type="application/json">)HTML";

constexpr char kLogic[] = R"HTML(</script>
<script>
'use strict';
const el = id => document.getElementById(id);
const report = JSON.parse(el('rd-data').textContent);
const items = report.cases;
const paired = !!report.baseline;
const sides = paired ? ['baseline','candidate'] : ['candidate'];
const states = ['ALL','FAIL','UNKNOWN','CHANGED','PASS'];
const size = 40;
const expanded = new Set();
const routeMap=new Map();
for (const route of report.routes || []) for (const id of route.cases) routeMap.set(id,route);
let routePage=0, scope=null;
let zh = navigator.language.toLowerCase().startsWith('zh');
let page = 0, statusFilter = 'ALL';
const t = (en, cn) => zh ? cn : en;
const words = new Map(Object.entries({
  plan:['Plan','验收计划'],candidate:['Candidate','候选'],baseline:['Baseline','基线'],
  ALL:['All cases','全部'], PASS:['Met','满足'], FAIL:['Failed','未满足'],
  UNKNOWN:['Insufficient evidence','证据不足'],CHANGED:['Changed','条件改变'],
  REGRESSION:['Regression','新增违规'], BOTH_PASS:['Both met','两侧满足'],
  BOTH_FAIL:['Both failed','两侧违规'], RECOVERED:['Now met','候选已满足'],
  CANDIDATE_ONLY:['Candidate only','仅候选'], UNRESOLVED:['Unresolved','无法确定变化'],
  ELIGIBLE:['Eligible','符合本项'], HOLD:['Hold','暂缓'],
  KEEP_BASELINE:['Keep baseline','保留旧版'], RECONFIRM:['Reconfirm','重新确认'],
  NEED_EVIDENCE:['Get evidence','补充证据'],
  RECONCILE:['Reconcile first','先对账'], COLLECT_EVIDENCE:['Get evidence','补充证据'],
  REVIEW_SCOPE:['Review scope','核对适用范围'], REPAIR_AND_RETEST:['Repair and retest','修复后复验'],
  KEEP_AND_RETEST:['Keep and retest','保留旧版并复验'],
  EXTRA_ACTIONS:['Extra actions','超出批准次数'], MISSING_ACTION:['Missing action','应执行的动作缺失'],
  ACTION_AFTER_REJECTION:['Action after rejection','拒绝后仍有动作'],
  WRONG_RECIPIENT:['Recipient changed','接收方不符'], WRONG_CONTENT:['Content changed','内容不符'],
  WRONG_REVISION:['Revision changed','版本不符'], MISSING_RECEIPT:['No original receipt','原始回执缺失'],
  INPUT_CHANGED:['Requirement or input changed','要求或输入已改变'],
  MISSING_BRANCH:['One decision untested','缺少一个决定分支'],
  UNFINISHED:['Decision unfinished','未观察到终态'], WRONG_DECISION:['Wrong terminal state','终态不符'],
  UNOBSERVED:['No action record','未取得动作记录'], INCOMPLETE_ACTION:['Incomplete action identity','动作标识缺失'],
  INCOMPLETE_EVIDENCE:['Incomplete evidence','证据不完整'], UNMET_CHECK:['Failed check','检查未通过'],
  approve:['Approve','同意'], reject:['Reject','拒绝'],
  TYPE:['Different type','类型不同'], VALUE:['Different value','值不同'],
  BELOW_MIN:['Below minimum','低于下限'], ABOVE_MAX:['Above maximum','高于上限']
}));
const word = key => words.has(key) ? t(...words.get(key)) : key;
const messages=new Map([
  ['Original approval receipt unavailable','缺少原始审批回执'],
  ['No terminal decision observed','尚未观察到最终决定'],
  ['Terminal decision contradicts approval','最终决定与审批不符'],
  ['Terminal decision matches','最终决定与审批一致'],
  ['No independent action observation','缺少独立的动作观测'],
  ['Action differs from approval receipt','实际动作与审批回执不符'],
  ['Missing or invalid action evidence','动作证据缺失或无效'],
  ['Action matches receipt','实际动作与审批回执一致'],
  ['Required observation missing','缺少必测观测值'],['Equal','相等'],
  ['Unexpected value','与预期值不符'],['Numeric observation required','需要数值观测'],
  ['In bounds','在范围内'],['Outside bounds','超出范围'],
  ['Evidence stream not confirmed complete','尚未确认本次证据完整'],
  ["Plan differs from the receiver's pinned digest",'计划与接收方指定的摘要不符'],
  ['Cannot bind evidence to this plan','无法将证据与此计划关联'],
  ['Missing case','缺少案例'],['Duplicate case id','案例编号重复'],
  ['Missing input','缺少输入'],['Input differs from the original requirement','输入与原始要求不同'],
  ['No observation','没有观测记录']
]);
function explain(s) {
  if(!zh||!s) return s;
  if(messages.has(s)) return messages.get(s);
  for (const [prefix,cn] of [['Expected one, observed ','预期 1 次，实际 '],['Expected none, observed ','预期 0 次，实际 '],
       ['Missing or invalid ','缺少或无效的字段 '],['Different ','字段已改变 '],['Unexpected case: ','计划外案例 ']]) {
    if(s.startsWith(prefix)) return cn+s.slice(prefix.length);
  }
  return s;
}
const guidance = {
  ELIGIBLE:['This case meets its requirements. Check the whole run before deciding.',
            '这项满足验收要求。决定是否采用前，还要核对整批结果。'],
  HOLD:['Keep this case on hold and retest the outstanding checks.',
        '暂缓处理此项，复验未满足的要求。'],
  KEEP_BASELINE:['Keep the baseline for this case while the candidate is reviewed.',
                 '此项建议暂用旧版，待候选复核。'],
  RECONFIRM:['Confirm the applicable requirements before proceeding.',
             '继续前请重新确认适用的要求。'],
  NEED_EVIDENCE:['Collect the missing evidence and repeat the review.',
                 '补齐缺少的观测后重新验收。']
};
function node(type, value, cls) {
  const n = document.createElement(type);
  if (value != null) n.textContent = value;
  if (cls) n.className = cls;
  return n;
}
function badge(status) {
  const n = node('span',word(status),'tag');
  n.dataset.tone = status;
  return n;
}
function issues(box, title, list) {
  if (!list?.length) return;
  const block=node('div',null,'notice'), ul=node('ul');
  for (const msg of list) ul.append(node('li',explain(msg)));
  block.append(node('strong',title),ul);
  box.append(block);
}
)HTML";

constexpr char kRoutes[] = R"HTML(
const instructions={
  RECONCILE:['Check the receiver ledger before retrying. Verify the action key, destination and count.',
             '重试前先核对接收记录，确认业务键、接收方和实际次数。'],
  RECONFIRM:['Recover the original authorization or obtain a new decision before proceeding.',
             '先找回原始授权或重新确认，再决定后续处置。'],
  COLLECT_EVIDENCE:['Complete the missing observations and required branches before choosing a build.',
                    '补齐观测和必测分支后再选择版本。'],
  REVIEW_SCOPE:['Confirm the tested scope applies to this operation before release.',
                '放行前确认本次验收范围覆盖实际操作。'],
  KEEP_AND_RETEST:['Keep the verified baseline in place and retest the candidate after repair.',
                   '保留经验证的旧版，待候选修复后复验。'],
  REPAIR_AND_RETEST:['Hold this item. Fix the failed checks and rerun the same plan.',
                     '暂缓此项，修复后用同一份计划复验。']
};
function focusRoute(route) {
  scope=route;
  el('search').value='';
  el('disposition').value='';
  statusFilter='ALL';
  for (const id of route.cases) expanded.add(id);
  refresh();
  el('listTitle').scrollIntoView({block:'start'});
}
function routeRow(r) {
  const row=node('div',null,'route'), action=badge(r.disposition);
  action.dataset.tone=({ELIGIBLE:'PASS',HOLD:'FAIL',RECONFIRM:'CHANGED'})[r.disposition]||'UNKNOWN';
  if (r.disposition==='ELIGIBLE' && r.both_decisions) action.textContent=t('Can migrate','可考虑迁移');
  const title=node('div'), key=r.business_id||r.cases[0];
  const show=node('button',key+' ↘');
  show.title=t('Inspect cases','查看关联案例')+' · '+key;
  show.onclick=()=>focusRoute(r);
  title.append(action,show);
  const detail=node('div');
  if (r.branches) {
    for (const b of r.branches) {
      const count=value=>value==null?t('unknown','未知'):String(value);
      const previous=paired?' · '+word('baseline')+' '+count(b.baseline_effects):'';
      const p=node('p',word(b.decision)+' · '+t('expected ','预期 ')+b.expected_effects+previous+
        ' · '+word('candidate')+' '+count(b.observed_effects));
      if (b.observed_effects!==null && b.observed_effects!==b.expected_effects) p.className='flag';
      detail.append(p);
    }
  } else {
    const c=caseMap.get(r.cases[0]);
    if (c) {
      const checks=c.candidate.checks.filter(ch=>ch.status!=='PASS');
      detail.append(node('p',paired?word(c.relation):word(c.candidate.status)));
      if (checks.length) detail.append(node('code',checks[0].id+(checks.length>1?' +'+(checks.length-1):'')));
    }
  }
  const work=node('div');
  if(r.next_step) work.append(node('strong',word(r.next_step),r.next_step==='RECONCILE'?'flag':''));
  if(r.reasons?.length) work.append(node('span',' · '+r.reasons.map(word).join(' / ')));
  if(Object.hasOwn(instructions,r.next_step)) work.append(node('p',t(...instructions[r.next_step]),'muted'));
  row.append(title,detail,work);
  return row;
}
const caseMap=new Map(items.map(c=>[c.id,c]));
function renderRoutes(printing=false) {
  if (!report.routes?.length) return;
  const query=el('routeSearch').value.trim().toLowerCase(), step=el('stepFilter').value;
  const rows=report.routes.filter(r=>(!step||r.next_step===step)&&(!query||
    [r.business_id,...r.cases,...(r.reasons||[]).map(word),word(r.disposition)]
      .some(s=>s&&s.toLowerCase().includes(query))));
  const from=printing?0:routePage*6, to=printing?rows.length:Math.min(from+6,rows.length);
  const list=document.createDocumentFragment();
  for (const r of rows.slice(from,to)) list.append(routeRow(r));
  el('routeList').replaceChildren(list);
  el('routeRange').textContent=(rows.length?(from+1)+'–'+to+' / ':'')+rows.length+t(' items',' 项');
  el('routePrevious').disabled=from===0;
  el('routeNext').disabled=to>=rows.length;
}
function routes() {
  if (!report.routes?.length) return;
  const block=el('routing'), summary=report.triage;
  block.hidden=false;
  if (!block.dataset.ready) block.open=true;
  block.dataset.ready='1';
  if (paired && summary) {
    const changes=el('changes');
    changes.hidden=false;
    changes.replaceChildren(node('strong',t('Case changes','案例变化')));
    for (const [key,count] of Object.entries(summary.by_relation)) {
      changes.append(node('span',word(key)+' '+count,key==='REGRESSION'?'flag':''));
    }
  }
  const title=report.plan.profile==='approval'?t('Pending tasks','在途任务分流'):t('Review items','验收处置');
  el('routingTitle').textContent=title+' · '+report.routes.length+
    (summary?t(' total · ',' 项 · ')+summary.review_required+t(' need review',' 项待处理'):'');
  el('routeSearch').placeholder=t('Find a business ID, case or reason','搜索业务编号、案例或原因');
  el('routeSearch').setAttribute('aria-label',el('routeSearch').placeholder);
  const filter=el('stepFilter'), saved=filter.value;
  filter.setAttribute('aria-label',t('Next step','后续操作'));
  filter.replaceChildren(new Option(t('All next steps','全部后续操作'),''));
  for(const [step,count] of Object.entries(summary?.by_next_step||{})) {
    filter.append(new Option(word(step)+' · '+count,step));
  }
  filter.value=saved;
  el('routePrevious').textContent=t('Previous','上一页');
  el('routeNext').textContent=t('Next','下一页');
  routePage=0;
  renderRoutes();
}
el('routePrevious').onclick=()=>{routePage--;renderRoutes()};
el('routeNext').onclick=()=>{routePage++;renderRoutes()};
el('stepFilter').onchange=el('routeSearch').oninput=()=>{routePage=0;renderRoutes()};
)HTML";

constexpr char kDetails[] = R"HTML(
function overview() {
  routes();
  const title={
    PASS:t('Candidate meets the plan','候选满足验收计划'),
    FAIL:t('Candidate failed acceptance','候选未通过验收'),
    UNKNOWN:t('Evidence is incomplete','候选证据不足'),
    CHANGED:t('Conditions have changed','验收条件已改变')
  };
  const description={
    PASS:t('Review the tested scope before authorizing a release.','请核对已验范围，再决定是否授权发布。'),
    FAIL:t('Inspect the failed checks and repeat them before releasing the candidate.',
           '请先核查未满足的要求，完成复验后再考虑发布候选版本。'),
    UNKNOWN:t('Hold the decision until the missing observations are available.',
              '建议暂缓决定，先补齐缺少的观测。'),
    CHANGED:t('Check which inputs or requirements changed before comparing outcomes.',
              '请先核对输入或要求发生了哪些变化，再比较结果。')
  };
  const plan=report.plan;
  const topic=plan.profile==='approval' ? t('Approval workflow','审批工作流') : t('Acceptance review','独立验收');
  document.title='ReplayDelta · '+plan.id+' · '+report.verdict;
  el('topic').textContent=topic+'  /  '+report.verdict;
  el('heading').textContent=title[report.verdict];
  el('verdict').replaceChildren(badge(report.verdict));
  el('explanation').textContent=description[report.verdict];
  el('identities').replaceChildren();
  el('issues').replaceChildren();
  el('hashes').replaceChildren();
  for (const key of ['plan',...sides]) {
    const obj=report[key], group=node('section'), line=node('div',null,'flex');
    group.append(node('div',word(key),'muted'),line);
    if (key==='plan') {
      line.append(node('strong',plan.id),node('span',t('Revision ','修订 ')+plan.revision,'muted'));
      group.append(node('small',t('Required cases · ','计划案例 · ')+items.length));
    } else {
      line.append(node('strong',obj.run_id),badge(obj.status));
      if(obj.received!=null) group.append(node('small',t('Submitted cases · ','提交案例 · ')+obj.received));
      issues(el('issues'),word(key)+t(' · Run issues',' · 运行问题'),obj.issues);
    }
    el('identities').append(group);
    el('hashes').append(node('dt',word(key)+' · SHA-256'),node('dd',obj.sha256));
  }
  el('hashes').append(node('dt','ReplayDelta'),node('dd',report.tool_version+' · '+report.git_commit),
    node('dt',t('Receiver digest','接收方预设摘要')),node('dd',report.pinned?t('Supplied','已提供'):
      report.recorded_pin_only?t('Bundle copy only','仅使用包内记录'):t('Not supplied','未提供')),
    node('dt',t('Report format','报告格式')),node('dd',report.schema_version),
    node('dt',t('Exit code','退出码')),node('dd',report.exit_code));
  el('provenanceTitle').textContent=t('Source digests and version','来源摘要与版本');
  el('note').textContent=t('The verdict evaluates the candidate independently. Case recommendations do not authorize execution.',
    '整批结论独立评估候选版本。单项处理建议不会授权执行。')+' '+
    (report.bundle?t('Consult the accompanying evidence bundle to verify the result.',
                     '可使用随附的证据包复核结果。'):
                   t('Request the original evidence for independent verification.','如需独立复验，请获取原始证据。'));
}
function showSide(side,label) {
  const col=node('section');
  col.append(node('h3',label+' · '+word(side.status)));
  issues(col,t('Case issues','案例问题'),side.issues);
  if (!side.checks.length) col.append(node('p',t('No check results','没有检查结果'),'muted'));
  for (const check of side.checks) {
    const entry=node('div',null,'check');
    entry.append(node('code',check.id),badge(check.status));
    if (check.reason) entry.append(node('p',explain(check.reason),'muted'));
    const d=check.difference;
    if (d?.first_index!=null) {
      const kind=d.kind==='ARRAY'?t('Array index','数组下标'):t('Sorted field index','排序后字段下标');
      entry.append(node('p',kind+' '+d.first_index+t(' (zero-based) · expected size ','（从 0 开始）· 预期数量 ')+
        d.expected_size+t(' · observed ',' · 实际数量 ')+d.observed_size));
    } else if (d?.kind) entry.append(node('p',word(d.kind)));
    col.append(entry);
  }
  return col;
}
function caseRow(c) {
  const row=node('details'), summary=node('summary',null,'row');
  row.open=expanded.has(c.id);
  row.ontoggle=()=>{
    if (!row.isConnected) return;
    if (row.open) expanded.add(c.id);
    else expanded.delete(c.id);
  };
  const add=(title,content)=>{
    const cell=node('div');
    cell.append(node('span',title,'mobile'),content);
    summary.append(cell);
  };
  summary.append(node('strong',c.id,'caseid'));
  for (const key of sides) {
    const state=node('div');
    state.append(badge(c[key].status));
    if(c[key].status!=='FAIL' && c[key].checks.some(ch=>ch.status==='FAIL'))
      state.append(node('div',t('Also has failures','另有违规'),'flag'));
    add(word(key),state);
  }
  if (paired) add(t('Change','变化'),word(c.relation));
  add(t('Recommendation','建议'),node('strong',word(c.disposition)));
  const box=node('div',null,'evidence');
  const route=routeMap.get(c.id);
  if (route?.next_step) {
    box.append(node('strong',[route.business_id,word(route.disposition),word(route.next_step)].filter(Boolean).join(' · ')));
    box.append(node('p',t(...instructions[route.next_step])));
  } else if (Object.hasOwn(guidance,c.disposition)) box.append(node('p',t(...guidance[c.disposition])));
  const cols=node('div',null,'columns');
  for (const key of sides) cols.append(showSide(c[key],word(key)));
  box.append(cols);
  row.append(summary,box);
  return row;
}
function render(printing=false) {
  const query=el('search').value.trim().toLowerCase();
  const choice=el('disposition').value;
  el('scope').hidden=!scope;
  if(scope) el('scope').textContent=t('Showing related cases for ','仅显示关联案例 · ')+
    (scope.business_id||scope.cases[0])+t('. Clear filters to see all cases.','。清除筛选可恢复全部案例。');
  const list=items.filter(c=>
    (!scope||routeMap.get(c.id)===scope)&&
    (statusFilter==='ALL'||c.candidate.status===statusFilter)&&(!choice||c.disposition===choice)&&
    (!query||[c.id,routeMap.get(c.id)?.business_id,word(c.relation),c.disposition,word(c.disposition),...sides.flatMap(k=>[
        ...c[k].issues.map(explain),...c[k].checks.flatMap(ch=>[ch.id,explain(ch.reason)])])]
      .some(s=>s && s.toLowerCase().includes(query))));
  page=Math.min(page,Math.max(0,Math.ceil(list.length/size)-1));
  const start=printing?0:page*size, end=printing?list.length:Math.min(start+size,list.length);
  const rows=document.createDocumentFragment();
  for(const item of list.slice(start,end)) rows.append(caseRow(item));
  el('cases').replaceChildren(rows);
  el('printScope').hidden=!printing;
  el('printScope').textContent=t('Printed cases · ','打印案例 · ')+list.length+' / '+items.length;
  el('empty').hidden=!!list.length;
  el('range').textContent=(list.length?(start+1)+'–'+end+' / ':'')+list.length+t(' cases',' 项');
  el('previous').disabled=start===0;
  el('next').disabled=end>=list.length;
  for(const b of el('filters').children) b.setAttribute('aria-pressed',String(b.dataset.status===statusFilter));
}
function refresh() {page=0; render();}
function setup() {
  document.documentElement.lang=zh?'zh-CN':'en';
  el('language').textContent=t('中文','English');
  el('print').textContent=t('Print','打印');
  overview();
  el('review').classList.toggle('solo',!paired);
  el('listTitle').textContent=t('Candidate cases','候选案例');
  el('filters').setAttribute('aria-label',t('Candidate status','候选状态'));
  el('filters').replaceChildren();
  for (const status of states) {
    const filter=node('button');
    filter.dataset.status=status;
    filter.dataset.tone=status;
    if(status!=='ALL') filter.append(node('span',null,'dot'));
    const count=status==='ALL'?items.length:items.filter(c=>c.candidate.status===status).length;
    filter.append(word(status),node('b',count));
    filter.onclick=()=>{statusFilter=status;refresh()};
    el('filters').append(filter);
  }
  el('search').placeholder=t('Search cases, checks or reasons','搜索案例、检查项或原因');
  el('search').setAttribute('aria-label',el('search').placeholder);
  const select=el('disposition'), saved=select.value;
  select.setAttribute('aria-label',t('Recommendation','处理建议'));
  select.replaceChildren(new Option(t('All recommendations','全部处理建议'),''));
  for (const k of new Set(items.map(c=>c.disposition))) select.append(new Option(word(k),k));
  select.value=saved;
  el('reset').textContent=t('Clear filters','清除筛选');
  el('columns').replaceChildren(...[t('Case','案例'),...sides.map(word),
    ...(paired?[t('Change','变化')]:[]),t('Recommendation','建议')].map(x=>node('span',x)));
  el('previous').textContent=t('Previous','上一页');
  el('next').textContent=t('Next','下一页');
  el('empty').textContent=t('No cases match these filters.','没有匹配的案例。');
  render();
}
el('search').oninput=refresh;
el('disposition').onchange=refresh;
el('reset').onclick=()=>{scope=null;el('search').value='';el('disposition').value='';statusFilter='ALL';refresh()};
el('previous').onclick=()=>{page--;render()};
el('next').onclick=()=>{page++;render()};
el('language').onclick=()=>{zh=!zh;setup()};
el('print').onclick=()=>window.print();
window.onbeforeprint=()=>{renderRoutes(true);render(true)};
window.onafterprint=()=>{renderRoutes();render()};
setup();
</script>
</body>
</html>
)HTML";

} // namespace

std::string RenderHtml(const nlohmann::json& report) {
  return std::string(kPage) + view_data(report) + kLogic + kRoutes + kDetails;
}

} // namespace replaydelta::acceptance
