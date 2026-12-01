"""Exercise both patcher CLIs on disposable writable source trees.

No real emulator checkout is required. Invalid flags must not change content
or timestamps, even when the tree contains copied files that revert could remove.
"""
import pathlib
import subprocess
import sys
import tempfile


def run(script, *args):
    return subprocess.run([sys.executable, str(script), *map(str, args)],
                          capture_output=True, text=True)


def state(root):
    return {str(p.relative_to(root)): (p.read_bytes(), p.stat().st_mtime_ns)
            for p in root.rglob("*") if p.is_file()}


def expect(result, code, fragment, stream="stderr"):
    if result.returncode != code or fragment not in getattr(result, stream):
        raise AssertionError((result.args, result.returncode, result.stdout, result.stderr))


def check(script, rel, core, option, typo, extra):
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp)
        src = root / rel
        src.mkdir(parents=True)
        (src / core).write_text("/* synthetic source */\n", encoding="utf-8")
        for patched in (False, True):
            if patched:
                (src / "se_export.c").write_text("/* copied source */\n", encoding="utf-8")
            before = state(root)
            for flags in (("--dry-run",), ("--chec",), ("-x",), (typo,),
                          ("--check", "--revert"), ("--revert", "--check"),
                          ("--revert", "--unknown"), ("--revert", option),
                          ("extra-root",), extra):
                expect(run(script, root, *flags), 2, "error:")
                if state(root) != before:
                    raise AssertionError((script, flags, "checkout modified"))
            expect(run(script, "--help"), 0, "SE_EXPORT", "stdout")
            expect(run(script), 2, "SE_EXPORT", "stdout")
            expect(run(script, root / "absent", "--check"), 4, "error:")
            expect(run(script, "--check", root, option), 3, "reporting only", "stdout")
            if state(root) != before:
                raise AssertionError((script, "read-only invocation modified checkout"))


integration = pathlib.Path(__file__).resolve().parents[1]
check(integration / "Mednafen/apply.py", "src/ss", "ss.cpp",
      "--with-pause", "--with-paus", ("--check", "--unknown"))
check(integration / "Yabause/apply.py", "yabause/src", "yabause.c",
      "--emu-name=Kronos", "--emu-nam=Kronos", ("--emu-name",))
print("Both patcher CLI checks passed.")
