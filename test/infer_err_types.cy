int getInt()
  return 1

int vi = 1
uint vu = 2
long vl = 3
ulong vul = 4
float vf = 1.5
double vd = 2.5

uint a1 = vi
long a2 = vi
ulong a3 = vi
double a4 = vi
int a5 = vu
long a6 = vu
int a7 = vl
ulong a8 = vl
long a9 = vul
double a10 = vf
float a11 = vd

long b1 = vi + 2
ulong b2 = (1 + vi) * 3
long b3 = getInt() + 1
long b4 = true ? vi : 2
long b5 = (int)1 + 2

int c1 = 1.5
uint c2 = 1.5
long c3 = 1.5
ulong c4 = 1.5
char c5 = 1.0
long c6 = 1 + 2.5
long c7 = inf

float d1 = ~1
double d2 = 1 & 2
double d3 = 1 << 2
double d4 = 5 % 2
double d5 = (1 | 2) + 3

char e1 = 256
char e2 = -1
char e3 = ~0
char e4 = 1 + 2

long f1 = 1 == 2
ulong f2 = 1 < 2
uint f3 = 1 and 2
uint f4 = !0

long[] g1 = [1, 2.5]
uint[] g2 = [1, vi]
double[] g3 = [1 & 2]

long retBad1()
  return 1.5

ulong retBad2()
  return vi

double retBad3()
  return 1 << 2



#! 11:9-11:10 Mismatched types, expected 'uint' but got 'int'.
#! 13:10-13:11 Mismatched types, expected 'ulong' but got 'int'.
#! 14:11-14:12 Mismatched types, expected 'double' but got 'int'.
#! 15:8-15:9 Mismatched types, expected 'int' but got 'uint'.
#! 16:9-16:10 Mismatched types, expected 'long' but got 'uint'.
#! 17:8-17:9 Mismatched types, expected 'int' but got 'long'.
#! 18:10-18:11 Mismatched types, expected 'ulong' but got 'long'.
#! 19:9-19:10 Mismatched types, expected 'long' but got 'ulong'.
#! 20:12-20:13 Mismatched types, expected 'double' but got 'float'.
#! 21:11-21:12 Mismatched types, expected 'float' but got 'double'.
#! 24:10-24:11 Mismatched types, expected 'ulong' but got 'int'.
#! 29:8-29:9 Mismatched types, expected 'int' but got 'float'.
#! 30:9-30:10 Mismatched types, expected 'uint' but got 'float'.
#! 31:9-31:10 Mismatched types, expected 'long' but got 'float'.
#! 32:10-32:11 Mismatched types, expected 'ulong' but got 'float'.
#! 33:9-33:10 Mismatched types, expected 'char' but got 'float'.
#! 34:9-34:10 Mismatched types, expected 'long' but got 'float'.
#! 35:9-35:10 Mismatched types, expected 'long' but got 'float'.
#! 37:10-37:11 Mismatched types, expected 'float' but got 'int'.
#! 38:11-38:12 Mismatched types, expected 'double' but got 'int'.
#! 39:11-39:12 Mismatched types, expected 'double' but got 'int'.
#! 40:11-40:12 Mismatched types, expected 'double' but got 'int'.
#! 41:11-41:12 Mismatched types, expected 'double' but got 'int'.
#! 43:9-43:10 Mismatched types, expected 'char' but got 'int'.
#! 44:9-44:10 Mismatched types, expected 'char' but got 'int'.
#! 45:9-45:10 Mismatched types, expected 'char' but got 'int'.
#! 46:9-46:10 Mismatched types, expected 'char' but got 'int'.
#! 48:9-48:10 Mismatched types, expected 'long' but got 'bool'.
#! 49:10-49:11 Mismatched types, expected 'ulong' but got 'bool'.
#! 50:9-50:10 Mismatched types, expected 'uint' but got 'bool'.
#! 51:9-51:10 Mismatched types, expected 'uint' but got 'bool'.
#! 53:17-53:20 Mismatched types, expected 'long' but got 'float'.
#! 54:17-54:19 Mismatched types, expected 'uint' but got 'int'.
#! 55:16-55:21 Mismatched types, expected 'double' but got 'int'.
#! 58:3-58:9 Mismatched types, expected 'long' but got 'float'.
#! 61:3-61:9 Mismatched types, expected 'ulong' but got 'int'.
#! 64:3-64:9 Mismatched types, expected 'double' but got 'int'.




