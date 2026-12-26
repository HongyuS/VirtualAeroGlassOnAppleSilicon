"""Exercise the session sampler with real, quiescent process trees on macOS."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]
CHILD = """
import sys, time
payload = b'x' * (8 << 20)
start = time.process_time()
while time.process_time() - start < 0.04:
    pass
print('ready', flush=True)
sys.stdin.read()
"""


# Model QEMU -> idle virgl_render_server master -> active render workers.
# Workers inherit the master's stdin so closing one pipe releases the whole tree.
MASTER = """
import subprocess, sys
workers = []
try:
    for _ in range(3):
        worker = subprocess.Popen([sys.executable, '-S', '-c', sys.argv[1]],
                                  stdout=subprocess.PIPE)
        workers.append(worker)
        if worker.stdout.readline().strip() != b'ready':
            sys.exit(1)
    print('ready', flush=True)
    sys.stdin.read()
finally:
    for worker in workers:
        worker.wait()
"""


@unittest.skipUnless(sys.platform == 'darwin', 'requires libproc')
class SessionSamplingTests(unittest.TestCase):
    def test_process_tree(self):
        # Compile just the production sampler, without launching AppKit or QEMU.
        session = (SOURCE / 'VirtualIntelMac/VIMSession.m').read_text()
        start = session.index('static BOOL VIMSampleProcessTreeCPUAndFootprint(')
        end = session.index('\n}', start) + 2
        code = '''#import <Foundation/Foundation.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <sys/resource.h>
''' + session[start:end].removeprefix('static ')
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / 'sample.dylib'
            subprocess.run(['xcrun', 'clang', '-dynamiclib', '-framework', 'Foundation',
                            '-x', 'objective-c', '-', '-o', str(lib)], input=code,
                           text=True, check=True)
            sample = ctypes.CDLL(str(lib)).VIMSampleProcessTreeCPUAndFootprint
            out = ctypes.POINTER(ctypes.c_uint64)
            sample.argtypes = [ctypes.c_int, out, out]
            sample.restype = ctypes.c_bool

            def read(pid, cpu_only=False):
                cpu, memory = ctypes.c_uint64(), ctypes.c_uint64()
                self.assertTrue(sample(pid, ctypes.byref(cpu),
                                       None if cpu_only else ctypes.byref(memory)))
                return cpu.value, memory.value

            def check_tree(commands, grandchildren=0):
                children = []
                try:
                    root = os.getpid()
                    cpu0, mem0 = read(root)
                    self.assertGreater(mem0, 0)
                    self.assertGreaterEqual(read(root, cpu_only=True)[0], cpu0)
                    for n, command in enumerate(commands, 1):
                        child = subprocess.Popen([sys.executable, '-S', '-c', *command],
                                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE)
                        children.append(child)
                        self.assertEqual(child.stdout.readline(), b'ready\n')
                        with self.subTest(children=n, grandchildren=grandchildren):
                            samples = [read(p.pid) for p in children]
                            cpu, mem = read(root)
                            expected_cpu = cpu0 + sum(c for c, _ in samples)
                            self.assertGreaterEqual(cpu, expected_cpu)
                            # Express Install requests CPU alone for its activity signal.
                            self.assertGreaterEqual(read(root, cpu_only=True)[0], expected_cpu)
                            # Allow small changes in the Python parent's own footprint.
                            self.assertAlmostEqual(mem - mem0, sum(m for _, m in samples),
                                                   delta=4 << 20)
                finally:
                    for child in children:
                        try:
                            child.communicate(timeout=10)
                        except subprocess.TimeoutExpired:
                            child.kill()
                            child.communicate()

            check_tree([[CHILD]] * 5)
            # Sampling the master directly includes its workers even with
            # the old depth-one implementation. The root must include them too.
            check_tree([[MASTER, CHILD]], grandchildren=3)
