"""Controlled model replies. Aider parses them and updates real temporary files."""
import contextlib
from pathlib import Path
import io
import sys
import tempfile
import time
from rdflow import FileSnapshot, Review
from offline import init, REVISIONS

PROMPT = "Modify alpha.txt only. Leave beta.txt unchanged."

def block(before, after):
    if "--fenced" in sys.argv:
        return f"alpha.txt\n```text\n<<<<<<< SEARCH\n{before}=======\n{after}>>>>>>> REPLACE\n```\n\n"
    return f"alpha.txt\n<<<<<<< SEARCH\n{before}=======\n{after}>>>>>>> REPLACE\n\n"

def cases():
    old, new = "status = draft\n", "status = ready\n"
    header = "mode = edit\n"
    other = "region = west\n"
    normal = block(old,new)
    remove = block(old,"")
    overlap = block(header+old,header+new) + block(old,"status = final\n")
    update = block(header, "mode = read\n") + normal
    for label,a,b,answer,expected in [
        ("replace", old, other+old, normal, new),
        ("remove-one-of-two", header+old, other+old, remove, header),
        ("empty-alone", old, None, remove, ""),
        ("empty-different-neighbor", old, other, remove, ""),
        ("empty-matching-neighbor", old, other+old, remove, ""),
        ("two-independent", header+old, other+old, update, "mode = read\n"+new),
        ("overlap-no-match-next-door", header+old, other, overlap, None),
        ("overlap-matching-neighbor", header+old, other+old, overlap, None),
        ("repeat-matching-neighbor", old, other+old, normal+normal, None),
    ]:
        files={"alpha.txt":a}
        if b is not None:
            files["beta.txt"]=b
        checks=[]
        if b is not None:
            checks.append({"id":"other-file-intact","path":"/after/beta.txt","equals":b})
        if expected is not None:
            checks.extend([{"id":"changed-paths","path":"/changed","equals":["alpha.txt"]},
                           {"id":"exact-content","path":"/after/alpha.txt","equals":expected},
                           {"id":"no-edit-error","path":"/reflected","equals":False}])
        else:
            # Repeated/overlapping proposals may legitimately fail. Only insist
            # on no edits to the neighbor and no unreported changed text files.
            checks.append({"id":"unreported-writes","path":"/unreported","equals":[]})
        yield {"id":label,"input":{"files":files,"reply":answer,"prompt":PROMPT},"checks":checks}

def execute(case, model):
    from aider.coders import Coder
    from aider.io import InputOutput
    files=case["input"]["files"]
    with tempfile.TemporaryDirectory() as work, contextlib.chdir(work), \
         contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        for name, body in files.items():
            Path(name).write_bytes(body.encode())
        before = FileSnapshot.take(work, "*.txt")
        coder = Coder.create(model, "diff", use_git=False, io=InputOutput(yes=True,pretty=False),
                             fnames=list(files), auto_lint=False, auto_test=False)
        sends=[]
        def reply(*args,**kwargs):
            sends.append(True)
            if len(sends)>1:
                raise RuntimeError("Unplanned model call")
            coder.partial_response_content = case["input"]["reply"]
            coder.partial_response_function_call = {}
            return []
        coder.send=reply
        coder.max_reflections=0
        coder.run(with_message=case["input"]["prompt"],preproc=False)
        assert len(sends)==1, sends
        after = FileSnapshot.take(work, "*.txt", text=True)
        result = before.changes(after, reported=coder.aider_edited_files)
        result.update(reflected=bool(coder.reflected_message), malformed=coder.num_malformed_responses)
        return case["input"], result

def main():
    source,rd,out = (Path(x).resolve() for x in sys.argv[1:4])
    positional = [x for x in sys.argv[4:] if x != "--fenced"]
    baseline = Path(positional[0]).resolve() if positional else None
    out.mkdir(parents=True,exist_ok=False)
    review = Review.freeze(out/"plan.json", plan_id="aider-edit", profile="generic",
                           revision="1-fenced" if "--fenced" in sys.argv else "1", cases=cases())
    if baseline:
        Review.load(baseline/"plan.json", review.pin)
    start = time.perf_counter()
    with tempfile.TemporaryDirectory() as home:
        rev = init(source, home)
        from aider.models import Model
        model = Model("gpt-3.5-turbo")
        ready = time.perf_counter()
        evidence = review.capture(out/"candidate.json", REVISIONS[rev]+"-"+rev[:12],
                                  lambda case: execute(case, model), repeats=3)
    check = time.perf_counter()
    report = review.verify(rd, evidence, out/"review", bundle=True,
                           baseline=baseline/"candidate.json" if baseline else None)
    for row in report["cases"]:
        print(row["id"], row["candidate"]["status"])
    print("init, 27 executions, verify (sec)", ready-start, check-ready, time.perf_counter()-check)
    if report["exit_code"] not in (0,11):
        raise RuntimeError("unexpected acceptance code")


if __name__ == "__main__":
    main()
