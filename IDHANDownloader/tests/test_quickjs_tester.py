"""Exercise the standalone runner through its command-line interface."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

# The spdlog prefix on each console line, e.g. "[2026-11-18 14:03:27.512] [info] [thread 12345] ".
LOG_PREFIX = re.compile(r"^\[\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3}\] \[\w+\] \[thread \d+\] ", re.MULTILINE)


def console_text(output):
    return LOG_PREFIX.sub("", output)


class QuickJSTesterTests(unittest.TestCase):
    executable: str

    def run_script(self, source, *arguments, suffix=".js", module=False):
        with tempfile.TemporaryDirectory(prefix="idhan-quickjs-") as directory:
            script = Path(directory) / f"feature{suffix}"
            script.write_text(source, encoding="utf-8")
            command = [self.executable]
            if module:
                command.append("--module")
            command.extend([str(script), *arguments])
            return subprocess.run(command, capture_output=True, text=True, timeout=5)

    def test_bindings_and_arguments_without_parser(self):
        result = self.run_script('''
            const headers = new Headers();
            headers.set("feature", scriptArgs[0]);
            const url = new URL("https://example.com/?feature=quickjs");
            const params = new URLSearchParams("a=one&a=two");
            console.log(headers.get("feature"), url.searchParams.get("feature"),
                        params.getAll("a").join(","), scriptArgs[1]);
        ''', "hello", "two words")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(console_text(result.stdout), "hello quickjs one,two two words\n")

    def test_console_streams_and_string_conversion(self):
        result = self.run_script('''
            print("hello", 42, null, undefined, {toString() { return "object"; }});
            console.info("info"); console.debug("debug");
            console.warn("warn"); console.error("error");
            print("a\\u0000b");
        ''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(console_text(result.stdout), "hello 42 null undefined object\ninfo\ndebug\na\0b\n")
        self.assertEqual(console_text(result.stderr), "warn\nerror\n")

    def test_promise_jobs_drain_and_late_handler_is_accepted(self):
        result = self.run_script('''
            const rejected = Promise.reject(new Error("handled"));
            Promise.resolve().then(() => rejected.catch(() => print("caught")));
            Promise.resolve().then(() => Promise.resolve().then(() => print("done")));
        ''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(console_text(result.stdout), "caught\ndone\n")

    def test_module_top_level_await(self):
        for options in ({"module": True}, {"suffix": ".mjs"}):
            with self.subTest(options=options):
                result = self.run_script('''
                    export const feature = await Promise.resolve("ready");
                    print(feature);
                ''', **options)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(console_text(result.stdout), "ready\n")

    def test_unfinished_module_fails(self):
        result = self.run_script("await new Promise(() => {});", module=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no jobs remain", result.stderr)

    def test_errors_fail_with_diagnostics(self):
        for source, message, module in (
                ("const = ;", "SyntaxError", False),
                ('throw new Error("sync failure");', "sync failure", False),
                ('Promise.resolve().then(() => { throw new Error("job failure"); });', "job failure", False),
                ('Promise.reject("rejection");', "rejection", False),
                ('await Promise.reject(new Error("await failure"));', "await failure", True),
                ('print({toString() { throw new Error("print failure"); }});', "print failure", False),
        ):
            with self.subTest(source=source):
                result = self.run_script(source, module=module)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)

    def test_usage_and_missing_file(self):
        for arguments, success in ((["--help"], True), ([], False), (["--module"], False)):
            with self.subTest(arguments=arguments):
                result = subprocess.run([self.executable, *arguments], capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode == 0, success)
                self.assertIn("Usage:", result.stdout + result.stderr)
        with tempfile.TemporaryDirectory(prefix="idhan-quickjs-") as directory:
            result = subprocess.run([self.executable, str(Path(directory) / "missing.js")],
                                    capture_output=True, text=True, timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Cannot open script:", result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    args = parser.parse_args()
    QuickJSTesterTests.executable = str(Path(args.executable).resolve())
    unittest.main(argv=[__file__])
