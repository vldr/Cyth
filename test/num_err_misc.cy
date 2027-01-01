any BadL = long
any BadUL = ulong
any BadD = double

void dupU(uint a)
void dupU(uint b)
void dupL(long a)
void dupL(long b)
void dupUL(ulong a)
void dupUL(ulong b)
void dupD(double a)
void dupD(double b)

void onlyL(long x)
void onlyL(string x)
void onlyU(uint x)
void onlyU(string x)
void onlyUL(ulong x)
void onlyUL(string x)
void onlyD(double x)
void onlyD(string x)
void onlyF(float x)
void onlyF(string x)

int[] arr = [1, 2]
string s = "ab"
int vi = 1
uint u = 1
long l = 1
ulong ul = 1
float vf = 1.5
double d = 1.5

arr[d]
s[d]

if d
  log("no")
while d
  break
!d
d ? 1 : 2

u.sqrt()
l.sqrt()
ul.sqrt()

onlyL(vi)
onlyU(vi)
onlyUL(vi)
onlyD(vf)
onlyF(vi)
onlyL(1.5)
onlyD(1 & 2)

#! 1:12-1:16 The type 'long' cannot be used.
#! 2:13-2:18 The type 'ulong' cannot be used.
#! 3:12-3:18 The type 'double' cannot be used.
#! 6:6-6:10 Cannot overload 'dupU', parameter types conflict with another function.
#! 8:6-8:10 Cannot overload 'dupL', parameter types conflict with another function.
#! 10:6-10:11 Cannot overload 'dupUL', parameter types conflict with another function.
#! 12:6-12:10 Cannot overload 'dupD', parameter types conflict with another function.
#! 34:1-34:4 The index must be an 'int', 'uint', 'long' or 'ulong'.
#! 35:1-35:2 The index must be an 'int', 'uint', 'long' or 'ulong'.
#! 37:1-37:3 The condition expression must evaluate to a boolean.
#! 39:1-39:6 The condition expression must evaluate to a boolean.
#! 41:1-41:2 Mismatched types, expected 'bool' but got 'double'.
#! 42:1-42:2 The condition expression must evaluate to a boolean.
#! 44:3-44:7 No member named 'sqrt' in 'uint'.
#! 45:3-45:7 No member named 'sqrt' in 'long'.
#! 46:4-46:8 No member named 'sqrt' in 'ulong'.
#! 49:1-49:6 Cannot find a suitable overload: void(uint), void(string)
#! 50:1-50:7 Cannot find a suitable overload: void(ulong), void(string)
#! 51:1-51:6 Cannot find a suitable overload: void(double), void(string)
#! 52:1-52:6 Cannot find a suitable overload: void(float), void(string)
#! 53:1-53:6 Cannot find a suitable overload: void(long), void(string)
#! 54:1-54:6 Cannot find a suitable overload: void(double), void(string)
