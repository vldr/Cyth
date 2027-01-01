long smallL = -42
long bigNegL = -(1 << 40)
log((float)smallL)
# -42
log((float)bigNegL < -1000000000000.0)
# 1

ulong oneUL = 1
ulong topUL = oneUL << 63
log((float)topUL > 0.0)
# 1
log((ulong)(float)topUL)
# 9223372036854775808

double dSmall = 0.0000001
double dTiny = 0.0000000000000000000000000000000000000000000001
double dZero = 0.0
double dNegZero = -0.0
log((bool)dSmall)
# 1
log((bool)dTiny)
# 1
log((bool)dZero)
# 0
log((bool)dNegZero)
# 0

uint uChar = 0x12340042
ulong ulChar = (oneUL << 40) + 67
log((string)(char)uChar)
# B
log((string)(char)ulChar)
# C

ulong ulMix = (oneUL << 40) + 0xFFFFFFFF
ulong ulLow = (oneUL << 40) + 123
log((int)ulMix)
# -1
log((uint)ulMix)
# 4294967295
log((int)ulLow)
# 123
log((uint)ulLow)
# 123

float fBigU = 3000000000.0
float fBigL = 1099511627776.0
float fNegL = -1099511627776.0
log((uint)fBigU)
# 3000000000
log((long)fBigL)
# 1099511627776
log((long)fNegL)
# -1099511627776

float fHuge = 13835058055282163712.0
double dEdge = 9223372036854775808.0
double dHuge = 13835058055282163712.0
log((ulong)fHuge)
# 13835058055282163712
log((ulong)dEdge)
# 9223372036854775808
log((ulong)dHuge)
# 13835058055282163712

uint idU = 42
long idL = -42
ulong idUL = 42
double idD = 3.5
log((uint)idU)
# 42
log((long)idL)
# -42
log((ulong)idUL)
# 42
log((double)idD)
# 3.5
