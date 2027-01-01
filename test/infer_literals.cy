uint uMax = 4294967295
log(uMax)
# 4294967295

long lMax = 9223372036854775807
log(lMax)
# 9223372036854775807
long lMin = -9223372036854775807 - 1
log(lMin)
# -9223372036854775808

ulong ulOverI64 = 9223372036854775808
log(ulOverI64)
# 9223372036854775808
ulong ulMax = 18446744073709551615
log(ulMax)
# 18446744073709551615
ulong ulHex = 0xFFFF_FFFF_FFFF_FFFF
log(ulHex)
# 18446744073709551615

double dBig = 5_000_000_000
log(dBig)
# 5000000000
double dPrec = 0.625
log("" + dPrec)
# 0.625

char cMax = 255
log((int)cMax)
# 255

uint uTilde = ~0
log(uTilde)
# 4294967295
long lTilde = ~0
log(lTilde)
# -1
ulong ulTilde = ~0
log(ulTilde)
# 18446744073709551615

long lTree = (1 << 40) + (1 << 35) - (1 << 30)
log(lTree)
# 1132797624320
ulong ulTree = (1 << 63) + (1 << 40)
log(ulTree)
# 9223373136366403584
long lNegTree = -((1 << 40) + 5)
log(lNegTree)
# -1099511627781

int iDiv = 1 / 2
log(iDiv)
# 0
double dDiv = 1 / 2
log(dDiv)
# 0.5
double dMixed = 1 + 2.5 + (3 * 4) - (1 / 4)
log(dMixed)
# 15.25

bool t = true
bool f = false
long terL = t ? (1 << 40) : (1 << 41)
log(terL)
# 1099511627776
ulong terUL = f ? 0 : ~0
log(terUL)
# 18446744073709551615
double terNested = f ? 1 : (f ? 2 : 1 / 4)
log(terNested)
# 0.25

long varL = 100
log(f ? varL : 10 + 20)
# 30
