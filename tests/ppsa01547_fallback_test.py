"""Exercise the compatibility patch's copy functions with failing debugger stubs."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
workflow = (root / ".github/workflows/build-14-42-ppsa01547.yml").read_text()
patch = workflow.split("          @@ -65,14 +68,14 @@\n", 1)[1].split("          @@ ", 1)[0]
functions = "\n".join(line[11:] for line in patch.splitlines() if line[10] in "+ ")
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "test"
    source = """
#include <cassert>
#include <cstdint>
#include <mutex>
#include <sys/types.h>
struct { int mdbg, failed; } g_stats{};
std::mutex& kernelLock() { static std::mutex m; return m; }
void statsTick() {}
int logs, result = -1;
void logf(const char*) { ++logs; }
int mdbg_copyin(pid_t, const void*, intptr_t, size_t) { return result; }
int mdbg_copyout(pid_t, intptr_t, void*, size_t) { return result; }
""" + functions + """
int main() {
    char b = 0;
    assert(!copyOut(1, 0, &b, 1));
    assert(!copyIn(1, 0, &b, 1));
    assert(logs == 1 && g_stats.failed == 2 && !g_stats.mdbg);
    result = 0;
    assert(copyOut(1, 0, &b, 1));
    assert(copyIn(1, 0, &b, 1));
    assert(g_stats.failed == 2 && g_stats.mdbg == 2);
}
"""
    subprocess.run(["c++", "-std=c++17", "-pthread", "-x", "c++", "-", "-o", str(binary)],
                   input=source, text=True, check=True)
    subprocess.run([str(binary)], check=True)
