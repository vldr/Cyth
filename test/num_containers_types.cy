uint gU = 100
long gL = -5000000000
ulong gUL = 5000000000
double gD = 12.75

void bumpGlobals()
  gU += 5
  gL -= 1000000000
  gUL += 1000000000
  gD *= 2.0

bumpGlobals()
log(gU)
# 105
log(gL)
# -6000000000
log(gUL)
# 6000000000
log(gD)
# 25.5

class Packed
  char c1
  uint u
  char c2
  long l
  double d
  char c3
  ulong ul

Packed p = Packed()
log(p.u)
# 0
log(p.l)
# 0
log(p.d)
# 0
log(p.ul)
# 0

p.c1 = 'X'
p.u = 0xFFFFFFFF
p.c2 = 'Y'
p.l = -9000000000
p.d = 3.625
p.c3 = 'Z'
p.ul = 9000000000

log((string)p.c1)
# X
log(p.u)
# 4294967295
log(p.l)
# -9000000000
log("" + p.d)
# 3.625
log(p.ul)
# 9000000000

double addD(double a, double b)
  return a + b

ulong addUL(ulong a, ulong b)
  return a + b

double(double, double) fpD = addD
ulong(ulong, ulong) fpUL = addUL

log(fpD(1.25, 2.5))
# 3.75
log(fpUL(10000000000, 20000000000))
# 30000000000

class Box<T>
  T v
  void __init__(T v)
    this.v = v

log(Box<uint>(0xFFFFFFFF).v)
# 4294967295
log(Box<long>(-9000000000).v)
# -9000000000
log(Box<ulong>(9000000000).v)
# 9000000000
log(Box<double>(2.75).v)
# 2.75

alias U64 = ulong
alias F64 = double

log(U64(8800000000))
# 8800000000

log(F64())
# 0

any SmallNum = int | uint | float
SmallNum s = (uint)0xFFFFFFFF

log(s is uint)
# 1

log((uint)s)
# 4294967295

match s
  case int v
    log("int")
  case uint v
    log("uint:" + v)
  case float v
    log("float")

# uint:4294967295

uint hu = 123
long hl = 123
ulong hul = 123
double hd = 12.5

log(hu.hash())
# 123

log(hl.hash())
# 123

log(hul.hash())
# 123

log(hd.hash() != 0)
# 1

double d64 = 64.0
log(d64.sqrt())
# 8

double d2 = 64.0
double(double) dSqrt = d2.sqrt
log("" + dSqrt(d2))
# 8

char c = 10
int i = 20
uint u = 30
long l = 40
ulong ul = 50
float f = 1.5
double d = 2.5

log(c + u)
# 40
log(c + l)
# 50
log(c + ul)
# 60
log(u + f)
# 31.5
log(i + d)
# 22.5
log(u + d)
# 32.5
log(l + d)
# 42.5
log(ul + d)
# 52.5
log(f + d)
# 4
