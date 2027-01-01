"""Exercise XP bounds helpers without loading a display driver or submitting DP2."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]


def definition(source, name):
    start = re.search(rf"(?m)^static [^\n]+\b{re.escape(name)}\(", source)
    if start is None:
        raise AssertionError(f"Missing production helper: {name}")
    brace = source.index("{", start.start())
    if ";" in source[start.start():brace]:
        raise AssertionError(f"Expected a definition, not a declaration: {name}")
    line_end = source.index("\n", brace)
    inline_end = source.find("}", brace, line_end)
    end = inline_end if inline_end >= 0 else source.index("\n}", brace) + 1
    return source[start.start():end + 1] + "\n"


class XpDp2BoundsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dp2 = (SOURCE / "drivers/xp-vbe/vagdd.c").read_text()
        cls.dxbc = (SOURCE / "drivers/xp-neptune/triton9/tritonDxbc.c").read_text()

    def test_variable_commands_use_guard_before_consuming_payload(self):
        parser = definition(self.dp2, "VagD3D_DrawPrimitives2Impl")
        for op, checked_size in (
            ("CREATEPIXELSHADER", "8UL, codeBytes, 1UL"),
            ("SETPIXELSHADERCONSTI", "8UL, regCount, 16UL"),
            ("SETPIXELSHADERCONSTB", "8UL, regCount, 4UL"),
            ("LINELIST_IMM", "pad, cnt + 1UL, stride"),
            ("TRIANGLEFAN_IMM", "header, cnt + 2UL, stride"),
        ):
            with self.subTest(op=op):
                case = parser.split(f"case VAG_DP2OP_{op}:", 1)[1].split("\n        case ", 1)[0]
                self.assertRegex(
                    case,
                    rf"!VagDp2PayloadSize\(rem, {re.escape(checked_size)}, &advance\)\)\s*"
                    r"goto malformed_dp2;",
                )
        self.assertNotRegex(parser, r"pos\s*\+[^;{}\n]+<=\s*end")

    def test_surface_extent_reaches_vertex_reader_and_bulk_copy(self):
        self.assertIn("range->bytes = vbs->bufBytes", definition(self.dp2, "VagDp2VbRange"))
        self.assertIn("VagVertexByteOffset(dc->vbBytes, dc->vbStart", definition(self.dp2, "VagDrawVertex"))
        fetch = definition(self.dp2, "VagFetchTriVertices")
        self.assertEqual(fetch.count("VagDrawVertex(dc,"), 3)
        self.assertIn("(dc->vbBytes-dc->vbStart)/dc->stride", definition(self.dp2, "VagLegacyGeometryBatch"))

    def test_compiled_helpers_accept_exact_ranges_and_reject_short_ranges(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if cc is None:
            self.skipTest("A host C compiler is required for the bounds fixtures")
        fixture = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t ULONG, UINT;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef size_t SIZE_T;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef struct { uint8_t *pBegin, *pPtr; size_t cbAlloc; } DxbcWriter;
typedef struct { const UINT *p, *end; } TritonTokIter;
"""
        fixture += definition(self.dp2, "VagDp2PayloadSize")
        fixture += definition(self.dp2, "VagVertexByteOffset")
        fixture += definition(self.dxbc, "writerSize")
        fixture += definition(self.dxbc, "writerReserve")
        fixture += definition(self.dxbc, "tritonTokIterInit")
        fixture += definition(self.dxbc, "tritonTokIterNext")
        fixture += r"""
int main(void) {
    ULONG out = 0;
    uint8_t bytes[32] = {0};
    DxbcWriter writer = {bytes, bytes + 8, sizeof(bytes)};
    const UINT good[] = {0, 3, (1u << 24) | 7u};
    const UINT truncated[] = {0, 4, (1u << 24) | 7u};
    const UINT empty[] = {0, 2};
    const UINT short_header[] = {0, 1};
    TritonTokIter it;
    const UINT *ins;
    UINT opcode, count;

    /* Header + instructions or inline vertices; exact fit and one short. */
    assert(VagDp2PayloadSize(72, 8, 4, 16, &out) && out == 72);
    assert(!VagDp2PayloadSize(71, 8, 4, 16, &out));
    assert(VagDp2PayloadSize(56, 8, 48, 1, &out) && out == 56);
    assert(!VagDp2PayloadSize(7, 8, 0, 1, &out));
    assert(VagDp2PayloadSize(71, 7, 4, 16, &out) && out == 71);
    assert(!VagDp2PayloadSize(70, 7, 4, 16, &out));
    assert(!VagDp2PayloadSize(72, 8, 4, 0, &out));
    /* Scalar math only: no kernel buffers or parser calls in this test. */
    assert(!VagDp2PayloadSize(UINT32_MAX, 8, UINT32_MAX, 16, &out));

    /* A byte-offset vertex binding and a signed base can address the final
     * complete vertex or an earlier part of the same allocation. */
    assert(VagVertexByteOffset(128, 16, 16, 6, 0, &out) && out == 112);
    assert(!VagVertexByteOffset(127, 16, 16, 6, 0, &out));
    assert(!VagVertexByteOffset(128, 16, 16, 7, 0, &out));
    assert(VagVertexByteOffset(128, 16, 16, 0, -16, &out) && out == 0);
    assert(!VagVertexByteOffset(128, 16, 16, 0, -17, &out));
    assert(VagVertexByteOffset(128, 0, 16, 2, -16, &out) && out == 16);
    assert(!VagVertexByteOffset(128, 128, 16, 0, 0, &out));
    assert(!VagVertexByteOffset(128, 0, 16, UINT32_MAX, 0, &out));
    assert(!VagVertexByteOffset(128, 0, 16, 0, INT32_MIN, &out));

    assert(writerReserve(&writer, 24));
    assert(!writerReserve(&writer, 25));
    assert(!writerReserve(&writer, SIZE_MAX));
    writer.pPtr = bytes + sizeof(bytes);
    assert(writerReserve(&writer, 0));
    assert(!writerReserve(&writer, 1));

    assert(tritonTokIterInit(&it, good, sizeof(good)));
    assert(tritonTokIterNext(&it, &opcode, &ins, &count));
    assert(opcode == 7 && count == 1 && ins == good + 2);
    assert(!tritonTokIterNext(&it, &opcode, &ins, &count));
    assert(!tritonTokIterInit(&it, truncated, sizeof(truncated)));
    assert(!tritonTokIterInit(&it, short_header, sizeof(short_header)));
    assert(!tritonTokIterInit(&it, good, sizeof(UINT)));
    assert(tritonTokIterInit(&it, empty, sizeof(empty)));
    assert(!tritonTokIterNext(&it, &opcode, &ins, &count));
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="vag-xp-bounds-") as tmp:
            path = Path(tmp)
            (path / "fixture.c").write_text(fixture)
            subprocess.run(
                [cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "fixture.c", "-o", "fixture"],
                cwd=path,
                check=True,
            )
            subprocess.run([str(path / "fixture")], check=True)


if __name__ == "__main__":
    unittest.main()
