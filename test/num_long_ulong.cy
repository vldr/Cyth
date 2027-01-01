long defL
log(defL)
# 0
ulong defUL
log(defUL)
# 0

long oneL = 1
long bigL = oneL << 40
log(bigL + bigL)
# 2199023255552

long a = 10000000000
long b = 30000000000
log(a - b)
# -20000000000
log(-a / 3)
# -3333333333
log(-a % 3)
# -1

long d = 1000000
log(d * d)
# 1000000000000

long max32 = 0x7FFFFFFF
log(++max32)
# 2147483648
log(--max32)
# 2147483647

long hiL = oneL << 32
long min64 = oneL << 63
log(~min64)
# 9223372036854775807
log(min64 >> 63)
# -1
log(hiL > 0)
# 1
log(min64 < 0)
# 1
log(hiL != 0)
# 1

ulong zeroUL = 0
ulong oneUL = 1
ulong maxUL = zeroUL - oneUL
ulong topUL = oneUL << 63
ulong midUL = topUL - oneUL

log(maxUL)
# 18446744073709551615
log(maxUL + oneUL)
# 0
log(maxUL / 2)
# 9223372036854775807
log(maxUL % 10)
# 5
log(topUL >> 1)
# 4611686018427387904
log(maxUL >> 63)
# 1

log(maxUL > zeroUL)
# 1
log(topUL > midUL)
# 1
log(zeroUL < topUL)
# 1
log(maxUL >= topUL)
# 1
log(zeroUL <= maxUL)
# 1
log(maxUL < zeroUL)
# 0

ulong x = 0xFFFFFFFF
log(++x)
# 4294967296
log(--x)
# 4294967295
