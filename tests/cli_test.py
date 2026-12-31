"""End to end: stonec check, fmt and cards. Usage: cli_test.py <stonec> <golden dir>"""
import json
import pathlib
import subprocess
import sys
import tempfile

STONEC, GOLDEN = sys.argv[1], pathlib.Path(sys.argv[2])


def run(*args, code=0):
    done = subprocess.run([STONEC, *args], capture_output=True)
    assert done.returncode == code, (args, done.returncode, done.stdout, done.stderr)
    return done.stdout


HOST = str(GOLDEN / "host.stonehost")

with tempfile.TemporaryDirectory() as scratch:
    work = pathlib.Path(scratch)
    for name in ("dash", "guard", "quest"):
        source = (GOLDEN / f"{name}.stone").read_bytes().replace(b"\r\n", b"\n")
        path = work / f"{name}.stone"
        path.write_bytes(source)
        assert json.loads(run("check", "--format=agent", "--host", HOST, str(path)))["ok"]
        assert run("fmt", str(path)) == source
        run("fmt", "--check", str(path))
        path.write_bytes(source.replace(b"    ", b"  "))
        run("fmt", "--check", str(path), code=1)
        run("fmt", "--write", str(path))
        assert path.read_bytes() == source
        assert json.loads(run("cards", str(path)))["items"]

    bad = work / "bad.stone"
    bad.write_bytes(b"const X: i32 = 1\n")
    report = json.loads(run("check", "--format=agent", str(bad), code=1))
    error = report["errors"][0]
    assert error["code"] == "S0101" and error["fix"] == {"replace_with": "let", "confidence": "certain"}
    assert b"S0101" in run("check", str(bad), code=1)
    for args in (("fmt", str(bad)), ("fmt", "--write", str(bad))):
        done = subprocess.run([STONEC, *args], capture_output=True)
        assert done.returncode == 1 and done.stdout == b"" and b"S0101" in done.stderr, done
    assert bad.read_bytes() == b"const X: i32 = 1\n"

    script = work / "s.stone"
    original = b"behavior b() {\n    wait 1s\n}\n"
    script.write_bytes(original)
    edits = work / "edits.json"
    edits.write_text('{"edits":[{"op":"set","id":"r/0/0/0","field":"duration","value":"2s"}]}')
    reply = json.loads(run("cards", str(script), "--edit", str(edits), "--write"))
    assert reply["ok"] and script.read_bytes() == original.replace(b"1s", b"2s")
    edits.write_text(json.dumps(reply["inverse"]))
    run("cards", str(script), "--edit", str(edits), "--write")
    assert script.read_bytes() == original
    edits.write_text('{"edits":[{"op":"delete","id":"r/9"}]}')
    assert not json.loads(run("cards", str(script), "--edit", str(edits), code=1))["ok"]

    # the three examples together, with the schema of what they do
    examples = [str(work / f"{name}.stone") for name in ("dash", "guard", "quest")]
    schema = json.loads(run("check", "--schema", "--host", HOST, *examples))
    fight = next(s for s in schema["scripts"] if s["name"] == "fight")
    assert fight["emits"] == ["damage"] and 0 < fight["frame_bytes"] <= 1024, fight
    # the header alone
    assert json.loads(run("check", "--format=agent", "--host", HOST))["ok"]
    # a section nobody declares, and a semantic error in one of two files
    report = json.loads(run("check", "--format=agent", str(work / "guard.stone"), code=1))
    assert report["errors"][0]["code"] == "E0104", report
    wrong = work / "wrong.stone"
    wrong.write_bytes(b"fn f(n: i32) -> f32 { n }\n")
    report = json.loads(run("check", "--format=agent", "--host", HOST, examples[0], str(wrong), code=1))
    assert [e["file"] for e in report["errors"]] == [str(wrong)], report
    assert report["errors"][0]["fix"] == {"replace_with": "f32(n)", "confidence": "certain"}
    assert b":1:" in run("check", "--host", HOST, str(wrong), code=1)
    run("check", "--host", code=2)

    run("check", str(work / "missing.stone"), code=2)
    run("nonsense", code=2)

print("cli: ok")
