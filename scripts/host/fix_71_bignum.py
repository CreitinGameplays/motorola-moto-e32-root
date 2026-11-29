"""Insert the missing big-digit font + painters into diag_stage.h.

The earlier patch added the diag_number(n) CALL inside diag_milestone
but forgot to insert the definitions. This inserts the whole block
(font, diag_bigcell, diag_number) before the diag_milestone function.
"""
import pathlib

p = pathlib.Path("include/linux/diag_stage.h")
s = p.read_text()

assert "diag_digits[10]" not in s, "block already present"

block = """/* 5x7 digit font, MSB = leftmost column */
static const u8 diag_digits[10][7] = {
\t{0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e},\t/* 0 */
\t{0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e},\t/* 1 */
\t{0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f},\t/* 2 */
\t{0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e},\t/* 3 */
\t{0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02},\t/* 4 */
\t{0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e},\t/* 5 */
\t{0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e},\t/* 6 */
\t{0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},\t/* 7 */
\t{0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e},\t/* 8 */
\t{0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c},\t/* 9 */
};

/* one font cell scaled to cell x cell panel pixels */
static inline void diag_bigcell(unsigned int digit, unsigned int col,
\t\t\t\tunsigned int row, unsigned int x0,
\t\t\t\tunsigned int y0, unsigned int cell)
{
\tunsigned int r, c, x, y;

\tif (digit > 9)
\t\treturn;
\tfor (r = 0; r < 7; r++)
\t\tfor (c = 0; c < 5; c++)
\t\t\tif (diag_digits[digit][r] & (0x10 >> c))
\t\t\t\tfor (y = 0; y < cell; y++)
\t\t\t\t\tdiag_rect(x0 + col * (5 * cell + cell) + c * cell,
\t\t\t\t\t\t  y0 + row * (7 * cell + cell / 2) + y * cell,
\t\t\t\t\t\t  cell, cell, 0xff);
}

/* paint n (0..99) huge at three vertical positions: even when the
 * scanout shears or ghosts one copy, another stays readable */
static inline void diag_number(unsigned int n)
{
\tunsigned int y;

\tif (n > 99)
\t\tn = 99;
\tfor (y = 0; y < 3; y++) {
\t\tunsigned int y0 = 200U + y * 440U;
\t\tunsigned int x0 = 64U;

\t\tif (n >= 10) {
\t\t\tdiag_bigcell(n / 10, 0, 0, x0, y0, 32);
\t\t\tdiag_bigcell(n % 10, 1, 0, x0, y0, 32);
\t\t} else {
\t\t\tdiag_bigcell(n, 0, 0, x0 + 5 * 32, y0, 32);
\t\t}
\t}
}

"""

anchor = "static inline void diag_milestone(unsigned int n)"
assert s.count(anchor) == 1
s = s.replace(anchor, block + anchor, 1)
p.write_text(s)
print("font + painters inserted before diag_milestone")
