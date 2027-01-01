class Obj

Obj obj = Obj()
int[] arr = [1, 2]
int vi = 1
uint vu = 2
long vl = 3
ulong vul = 4
double vd = 2.5

vi + vu
vi + vl
vu + vul
vl + vul
vi == vl
vu < vul

vd % vd
vd & vd
vd | vd
vd ^ vd
vd << vd
vd >> vd
~vd

(uint)"123"
(long)"123"
(ulong)"123"
(double)"1.5"
(long)null
(double)null
(double)'a'
(char)vd
(ulong)obj
(long)arr
(int[])vl

#! 11:4-11:5 Mismatched types, expected 'int' but got 'uint'.
#! 12:4-12:5 Mismatched types, expected 'int' but got 'long'.
#! 13:4-13:5 Mismatched types, expected 'uint' but got 'ulong'.
#! 14:4-14:5 Mismatched types, expected 'long' but got 'ulong'.
#! 15:4-15:6 Mismatched types, expected 'int' but got 'long'.
#! 16:4-16:5 Mismatched types, expected 'uint' but got 'ulong'.
#! 18:4-18:5 Operator '%' is not defined for 'double'.
#! 19:4-19:5 Operator '&' is not defined for 'double'.
#! 20:4-20:5 Operator '|' is not defined for 'double'.
#! 21:4-21:5 Operator '^' is not defined for 'double'.
#! 22:4-22:6 Operator '<<' is not defined for 'double'.
#! 23:4-23:6 Operator '>>' is not defined for 'double'.
#! 24:1-24:2 Operator '~' is not defined for 'double'.
#! 26:2-26:6 Invalid type conversion from 'string' to 'uint'.
#! 27:2-27:6 Invalid type conversion from 'string' to 'long'.
#! 28:2-28:7 Invalid type conversion from 'string' to 'ulong'.
#! 29:2-29:8 Invalid type conversion from 'string' to 'double'.
#! 30:2-30:6 Invalid type conversion from 'null' to 'long'.
#! 31:2-31:8 Invalid type conversion from 'null' to 'double'.
#! 32:2-32:8 Invalid type conversion from 'char' to 'double'.
#! 33:2-33:6 Invalid type conversion from 'double' to 'char'.
#! 34:2-34:7 Invalid type conversion from 'Obj' to 'ulong'.
#! 35:2-35:6 Invalid type conversion from 'int[]' to 'long'.
#! 36:2-36:5 Invalid type conversion from 'long' to 'int[]'.
