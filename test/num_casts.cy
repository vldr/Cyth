int negInt = -5
uint maxU = 0xFFFFFFFF
uint bigU = 0x80000000
long oneL = 1
long hiL = (oneL << 32) + 65
long negL = -10000000000
ulong oneUL = 1
ulong topUL = oneUL << 63
ulong hiUL = oneUL << 32
float fPos = 12.75
double dPos = 3000000000.5
double dNeg = -3000000000.5
double dFrac = 12.9

log((uint)negInt)
# 4294967291
log((long)negInt)
# -5
log((ulong)negInt)
# 18446744073709551611
log((double)negInt)
# -5

log((int)maxU)
# -1
log((long)maxU)
# 4294967295
log((ulong)maxU)
# 4294967295
log((float)bigU)
# 2147483648
log((double)maxU)
# 4294967295

log((int)hiL)
# 65
log((uint)hiL)
# 65
log((string)(char)hiL)
# A
log((ulong)negL)
# 18446744063709551616
log((double)negL == -10000000000.0)
# 1
log((bool)(oneL << 32))
# 1

log((long)topUL)
# -9223372036854775808
log((double)topUL > 0.0)
# 1
log((bool)hiUL)
# 1

log((uint)fPos)
# 12
log((long)fPos)
# 12
log((ulong)fPos)
# 12
log((double)fPos)
# 12.75

log((int)dFrac)
# 12
log((uint)dPos)
# 3000000000
log((long)dNeg)
# -3000000000
log((ulong)dPos)
# 3000000000
log((float)dFrac > 12.0)
# 1
log((bool)0.0000001)
# 1
log((bool)0.0)
# 0

char ch = 'A'
log((uint)ch)
# 65
log((long)ch)
# 65
log((ulong)ch)
# 65

bool bt = true
log((uint)bt)
# 1
log((long)bt)
# 1
log((ulong)bt)
# 1
log((double)bt)
# 1

log("u=" + maxU)
# u=4294967295
log("l=" + negL)
# l=-10000000000
log("ul=" + (0 - oneUL))
# ul=18446744073709551615
double dPi = 3.625
log("d=" + dPi)
# d=3.625

class NumBox
  uint u
  long l
  ulong ul
  double d

NumBox box = NumBox()
box.u = 7
box.l = -9000000000
box.ul = 9000000000
box.d = 2.5
log((string)box)
# NumBox(\n u = 7,\n l = -9000000000,\n ul = 9000000000,\n d = 2.5\n)
