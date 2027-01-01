#include "array.h"
#include "checker.h"
#include "expression.h"
#include "ftoa.h"
#include "include/cyth.h"
#include "lexer.h"
#include "main.h"
#include "map.h"
#include "memory.h"
#include "parser.h"
#include "statement.h"

#include <ctype.h>
#include <gc.h>
#include <mir-gen.h>
#include <mir.h>
#include <setjmp.h>

#ifdef _WIN32
#include <Windows.h>
#else
#define __USE_GNU
#include <limits.h>
#include <pthread.h>
#include <signal.h>

#if defined(__linux__)
#include <ucontext.h>
#elif defined(__APPLE__)
#include <sys/ucontext.h>
#endif
#endif

#define cyth_static_string(name, value)                                                            \
  static struct                                                                                    \
  {                                                                                                \
    int size;                                                                                      \
    char data[sizeof(value)];                                                                      \
  } name = { .size = sizeof(value) - 1, .data = value }

array_def(MIR_type_t, MIR_type_t);
array_def(MIR_var_t, MIR_var_t);
array_def(MIR_op_t, MIR_op_t);
array_def(MIR_reg_t, MIR_reg_t);
array_def(MIR_item_t, MIR_item_t);
array_def(MIR_label_t, MIR_label_t);

typedef void (*Start)(void);
typedef int (*CySetJMP)(jmp_buf buf);
typedef void (*CyLongJMP)(jmp_buf buf, int n);
typedef struct _FUNCTION
{
  MIR_item_t func;
  MIR_item_t proto;
} Function;

struct _CY_VM
{
  jmp_buf* jmp;
  MIR_context_t ctx;
  MIR_module_t module;
  MIR_item_t function;
  MIR_label_t continue_label;
  MIR_label_t break_label;
  Start start;

  ArrayArrayStmt statements_list;
  MapSInt filenames;
  MapS64 typeids;
  MapStrbufMIR_item string_constants;
  MapMIR_item items;
  MapFunction functions;

  MIR_item_t thunk_addr;
  MIR_item_t thunk_size;

  Function panic;
  Function malloc;
  Function malloc_atomic;
  Function realloc;
  Function memcpy;
  Function memmove;
  Function push_jmp;
  Function set_jmp;
  Function pop_jmp;
  Function string_equals;
  Function string_bool_cast;
  Function string_int_cast;
  Function string_uint_cast;
  Function string_long_cast;
  Function string_ulong_cast;
  Function string_float_cast;
  Function string_double_cast;
  Function string_char_cast;

  int error;
  int logging;
  void (*error_callback)(const char* filename, int start_line, int start_column, int end_line,
                         int end_column, const char* message);
  void (*panic_callback)(const char* filename, const char* function, int line, int column);
  int (*import_callback)(CyVM* vm, const char* filename, const char* importer_filename);
};

static void generate_default_initialization(CyVM* vm, MIR_reg_t dest, DataType data_type);
static void generate_string_cast(CyVM* vm, Token token, MIR_reg_t dest, MIR_reg_t expr,
                                 MIR_reg_t depth, MIR_reg_t list, DataType data_type);
static void generate_expression(CyVM* vm, MIR_reg_t dest, Expr* expression);
static void generate_statement(CyVM* vm, Stmt* statement);
static void generate_statements(CyVM* vm, ArrayStmt* statements);
static void init_statement(CyVM* vm, Stmt* statement);
static void init_statements(CyVM* vm, ArrayStmt* statements);
static void init_function_declaration(CyVM* vm, FuncStmt* statement);
static void* push_jmp(CyVM* vm, void* new);
static void pop_jmp(CyVM* vm, void* old);
static CySetJMP generate_setjmp(void);
static CyLongJMP generate_longjmp(void);

uintptr_t panic_fp;
CyVM* panic_vm;

#ifdef _WIN32
PVOID panic_handler;
#else
static struct sigaction panic_sigsegv;
static struct sigaction panic_sigfpe;
static stack_t panic_sigstack;
#endif

static void error(CyVM* vm, Token token, const char* message)
{
  if (vm->error_callback)
    vm->error_callback(token.filename ? token.filename : "", token.start_line, token.start_column,
                       token.end_line, token.end_column, message);
}

static void panic(CyVM* vm, const char* what, uintptr_t pc, uintptr_t fp)
{
  if (vm->panic_callback)
    vm->panic_callback(what, what, 0, 0);

  for (MIR_item_t item = DLIST_TAIL(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_PREV(MIR_item_t, item))
  {
    if (item->item_type != MIR_func_item)
      continue;

    const uintptr_t base = (uintptr_t)item->u.func->machine_code;
    if (pc < base || pc > base + item->u.func->length)
      continue;

    uintptr_t offset = 0;

    for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, item->u.func->insns); insn != NULL;
         insn = DLIST_NEXT(MIR_insn_t, insn))
    {
      const uintptr_t ptr = base + offset;

      if (pc >= ptr && pc < ptr + insn->size)
      {
        if (insn->location.function && insn->location.line && insn->location.column)
        {
          if (vm->panic_callback)
            vm->panic_callback(MIR_alias_name(vm->ctx, insn->location.filename),
                               MIR_alias_name(vm->ctx, insn->location.function),
                               insn->location.line, insn->location.column);

          MIR_location_t* location = MIR_get_location(vm->ctx, insn->location.next);
          while (location)
          {
            if (location->function && location->line && location->column)
              if (vm->panic_callback)
                vm->panic_callback(MIR_alias_name(vm->ctx, location->filename),
                                   MIR_alias_name(vm->ctx, location->function), location->line,
                                   location->column);

            location = MIR_get_location(vm->ctx, location->next);
          }

          goto done;
        }
      }

      offset += insn->size;
    }
  }

done:
  if (!fp)
  {
#if defined(__clang__) || defined(__GNUC__)
    fp = (uintptr_t)__builtin_frame_address(0);
#elif defined(_MSC_VER)
    fp = (uintptr_t)_AddressOfReturnAddress() - 8;
#endif
  }

  uintptr_t panic_fp_min = (uintptr_t)alloca(sizeof(uintptr_t));

  while (fp >= panic_fp_min && fp <= panic_fp)
  {
    uintptr_t pc = *(uintptr_t*)(fp + sizeof(uintptr_t));

    for (MIR_item_t item = DLIST_TAIL(MIR_item_t, vm->module->items); item != NULL;
         item = DLIST_PREV(MIR_item_t, item))
    {
      if (item->item_type != MIR_func_item)
        continue;

      const uintptr_t base = (uintptr_t)item->u.func->machine_code;
      if (pc < base || pc > base + item->u.func->length)
        continue;

      uintptr_t offset = 0;

      for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, item->u.func->insns); insn != NULL;
           insn = DLIST_NEXT(MIR_insn_t, insn))
      {
        offset += insn->size;

        const uintptr_t ptr = base + offset;
        if (pc >= ptr && pc < ptr + insn->size)
        {
          if (insn->location.function && insn->location.line && insn->location.column)
          {
            if (vm->panic_callback)
              vm->panic_callback(MIR_alias_name(vm->ctx, insn->location.filename),
                                 MIR_alias_name(vm->ctx, insn->location.function),
                                 insn->location.line, insn->location.column);

            MIR_location_t* location = MIR_get_location(vm->ctx, insn->location.next);
            while (location)
            {
              if (location->function && location->line && location->column)
                if (vm->panic_callback)
                  vm->panic_callback(MIR_alias_name(vm->ctx, location->filename),
                                     MIR_alias_name(vm->ctx, location->function), location->line,
                                     location->column);

              location = MIR_get_location(vm->ctx, location->next);
            }

            goto next;
          }
        }
      }
    }

  next:
    fp = *(uintptr_t*)fp;
  }

  if (vm->jmp == NULL)
  {
    fprintf(stderr, "Panic was not caught, terminating program!\n");
    exit(-1);
  }

  vm->error = 1;
  generate_longjmp()(*vm->jmp, 1);
}

static MIR_insn_t generate_debug_info(CyVM* vm, Token token, MIR_insn_t insn)
{
  insn->location.line = token.start_line;
  insn->location.column = token.start_column;
  insn->location.function = MIR_alias(vm->ctx, vm->function->u.func->name);
  insn->location.filename = MIR_alias(vm->ctx, token.filename ? token.filename : "");

  return insn;
}

static void panic_callback(const char* filename, const char* function, int line, int column)
{
  static const char* previous_function;
  static int previous_line;
  static int previous_column;
  static int previous_count;

  if (line && column)
  {
    if (function == previous_function && line == previous_line && column == previous_column)
    {
      if (previous_count == 0)
        fprintf(stderr, "  at ...\n");

      previous_count++;
    }
    else
    {
      if (*filename)
        fprintf(stderr, "  at %s (%s:%d:%d)\n", function, filename, line, column);
      else
        fprintf(stderr, "  at %s:%d:%d\n", function, line, column);

      previous_count = 0;
    }
  }
  else
  {
    fprintf(stderr, "%s\n", function);
  }

  previous_function = function;
  previous_line = line;
  previous_column = column;
}

static void error_callback(const char* filename, int start_line, int start_column, int end_line,
                           int end_column, const char* message)
{
  fprintf(stderr, "%s%s%d:%d-%d:%d: error: %s\n", filename, *filename ? ":" : "", start_line,
          start_column, end_line, end_column, message);
}

static int import_callback(CyVM* vm, const char* filename, const char* importer_filename)
{
  if (!importer_filename)
    importer_filename = "";

  int last_index = 0;
  int index = 0;
  while (importer_filename[index] != '\0')
  {
    if (importer_filename[index] == '/' || importer_filename[index] == '\\')
      last_index = index + 1;

    index++;
  }

  bool absolute = false;

#ifdef _WIN32
  if (isalpha(filename[0]) && filename[1] == ':' && (filename[2] == '/' || filename[2] == '\\'))
    absolute = true;
  else if ((filename[0] == '/' || filename[0] == '\\') &&
           (filename[1] == '/' || filename[1] == '\\'))
    absolute = true;
#else
  absolute = filename[0] == '/';
#endif

  const char* path =
    absolute ? filename : memory_sprintf("%.*s%s", last_index, importer_filename, filename);

  return cyth_load_file(vm, path);
}

static int string_equals(CyString* left, CyString* right)
{
  return left == right ||
         (left->length == right->length && memcmp(left->data, right->data, left->length) == 0);
}

static CyString* string_int_cast(int n)
{
  uint64_t u = n;
  if (n < 0)
    u = -u;

  unsigned char data[24];
  int index = ftoa_format_base10(data, sizeof(data), u);
  if (n < 0)
    data[--index] = '-';

  int length = sizeof(data) - index;
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data + index, length);

  return result;
}

static CyString* string_uint_cast(unsigned int u)
{
  unsigned char data[24];
  int index = ftoa_format_base10(data, sizeof(data), u);

  int length = sizeof(data) - index;
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data + index, length);

  return result;
}

static CyString* string_long_cast(int64_t n)
{
  uint64_t u = n;
  if (n < 0)
    u = -u;

  unsigned char data[64];
  int index = ftoa_format_base10(data, sizeof(data), u);
  if (n < 0)
    data[--index] = '-';

  int length = sizeof(data) - index;
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data + index, length);

  return result;
}

static CyString* string_ulong_cast(uint64_t n)
{
  unsigned char data[64];
  int index = ftoa_format_base10(data, sizeof(data), n);

  int length = sizeof(data) - index;
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data + index, length);

  return result;
}

static CyString* string_double_cast(double n)
{
  unsigned char data[512];
  int length = ftoa(data, sizeof(data), 64, n);
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data, length);

  return result;
}

static CyString* string_float_cast(float n)
{
  const int bits = ((n < 0 ? -n : n) < 16777216) ? 32 : 64;

  unsigned char data[512];
  int length = ftoa(data, sizeof(data), bits, n);
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[length] = '\0';
  memcpy(result->data, data, length);

  return result;
}

static CyString* string_char_cast(char n)
{
  int length = 1;
  uintptr_t size = sizeof(CyString) + length + 1;

  CyString* result = GC_malloc_atomic(size);
  result->length = length;
  result->data[0] = n;
  result->data[length] = '\0';

  return result;
}

static CyString* string_bool_cast(bool n)
{
  cyth_static_string(true_string, "true");
  cyth_static_string(false_string, "false");

  return n ? (CyString*)&true_string : (CyString*)&false_string;
}

static bool data_type_is_pointer(DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_VOID:
  case TYPE_ALIAS:
  case TYPE_PROTOTYPE:
  case TYPE_PROTOTYPE_TEMPLATE:
  case TYPE_FUNCTION_TEMPLATE:
  case TYPE_FUNCTION_GROUP:
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER:
  case TYPE_FUNCTION_INTERNAL:
  case TYPE_FUNCTION_POINTER:
  case TYPE_NULL:
  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
  case TYPE_LONG:
  case TYPE_UNSIGNED_LONG:
  case TYPE_FLOAT:
  case TYPE_DOUBLE:
  case TYPE_BOOL:
  case TYPE_CHAR:
    return false;
  case TYPE_ANY:
  case TYPE_STRING:
  case TYPE_OBJECT:
  case TYPE_ARRAY:
    return true;
  }

  UNREACHABLE("Unexpected data type");
}

static MIR_type_t data_type_to_mir_type(DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_VOID:
  case TYPE_ALIAS:
  case TYPE_PROTOTYPE:
  case TYPE_PROTOTYPE_TEMPLATE:
  case TYPE_FUNCTION_TEMPLATE:
  case TYPE_FUNCTION_GROUP:
    return MIR_T_UNDEF;
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER:
  case TYPE_FUNCTION_INTERNAL:
  case TYPE_FUNCTION_POINTER:
  case TYPE_NULL:
  case TYPE_ANY:
  case TYPE_BOOL:
  case TYPE_CHAR:
  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
  case TYPE_LONG:
  case TYPE_UNSIGNED_LONG:
  case TYPE_STRING:
  case TYPE_OBJECT:
  case TYPE_ARRAY:
    return MIR_T_I64;
  case TYPE_FLOAT:
    return MIR_T_F;
  case TYPE_DOUBLE:
    return MIR_T_D;
  }

  UNREACHABLE("Unhandled data type");
}

static MIR_type_t data_type_to_sized_mir_type(DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_VOID:
  case TYPE_ALIAS:
  case TYPE_PROTOTYPE:
  case TYPE_PROTOTYPE_TEMPLATE:
  case TYPE_FUNCTION_TEMPLATE:
  case TYPE_FUNCTION_GROUP:
    return MIR_T_UNDEF;
  case TYPE_FUNCTION:
  case TYPE_FUNCTION_MEMBER:
  case TYPE_FUNCTION_INTERNAL:
  case TYPE_FUNCTION_POINTER:
  case TYPE_NULL:
  case TYPE_ANY:
  case TYPE_STRING:
  case TYPE_OBJECT:
  case TYPE_ARRAY:
    return MIR_T_I64;
  case TYPE_BOOL:
  case TYPE_CHAR:
    return MIR_T_U8;
  case TYPE_INTEGER:
    return MIR_T_I32;
  case TYPE_UNSIGNED_INTEGER:
    return MIR_T_U32;
  case TYPE_LONG:
    return MIR_T_I64;
  case TYPE_UNSIGNED_LONG:
    return MIR_T_U64;
  case TYPE_FLOAT:
    return MIR_T_F;
  case TYPE_DOUBLE:
    return MIR_T_D;
  }

  UNREACHABLE("Unhandled data type");
}

static MIR_type_t sized_mir_type_to_mir_type(MIR_type_t type)
{
  switch (type)
  {
  case MIR_T_F:
    return MIR_T_F;
  case MIR_T_D:
    return MIR_T_D;
  default:
    return MIR_T_I64;
  }

  UNREACHABLE("Unexpected mir type");
}

static MIR_insn_code_t sized_mir_type_to_mov_type(MIR_type_t type)
{
  switch (type)
  {
  case MIR_T_F:
    return MIR_FMOV;
  case MIR_T_D:
    return MIR_DMOV;
  default:
    return MIR_MOV;
  }

  UNREACHABLE("Unexpected mir type");
}

static MIR_insn_code_t data_type_to_mov_type(DataType data_type)
{
  return sized_mir_type_to_mov_type(data_type_to_sized_mir_type(data_type));
}

static const char* data_type_to_sized_mir_type_string(CyVM* vm, const char* prefix,
                                                      DataType data_type)
{
  return memory_sprintf("%s.%s.%s", prefix,
                        MIR_type_str(vm->ctx, data_type_to_sized_mir_type(data_type)),
                        data_type_is_pointer(data_type) ? "" : "atomic");
}

static MIR_item_t data_type_to_proto(CyVM* vm, DataType data_type)
{
  const char* name = data_type_to_string(data_type);
  MIR_item_t item = map_get_mir_item(&vm->items, name);

  if (!item)
  {
    assert(data_type.type == TYPE_FUNCTION || data_type.type == TYPE_FUNCTION_INTERNAL ||
           data_type.type == TYPE_FUNCTION_MEMBER || data_type.type == TYPE_FUNCTION_POINTER);

    DataType return_data_type;
    ArrayDataType parameter_types;
    expand_function_data_type(data_type, &return_data_type, &parameter_types);

    ArrayMIR_var_t vars;
    array_init(&vars);

    DataType parameter_type;
    array_foreach(&parameter_types, parameter_type)
    {
      MIR_var_t var;
      var.name = memory_sprintf("%d", _i);
      var.type = data_type_to_sized_mir_type(parameter_type);

      array_add(&vars, var);
    }

    item = MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", data_type_to_string(data_type)),
                             return_data_type.type != TYPE_VOID,
                             (MIR_type_t[]){ data_type_to_sized_mir_type(return_data_type) },
                             vars.size, vars.elems);

    map_put_mir_item(&vm->items, name, item);
  }

  return item;
}

static uint64_t any_type_id(AnyStmt* any, DataType data_type)
{
  DataType other_data_type;
  array_foreach(&any->data_types, other_data_type)
  {
    if (equal_data_type(data_type, other_data_type))
      return _i + 1;
  }

  UNREACHABLE("Type id was not found");
}

static FuncStmt* get_function_member(DataType data_type, const char* name)
{
  if (data_type.type != TYPE_OBJECT)
    return NULL;

  ClassStmt* class = data_type.class;
  VarStmt* variable = map_get_var_stmt(class->members, name);

  if (!variable || variable->data_type.type != TYPE_FUNCTION_MEMBER)
    return NULL;

  FuncStmt* function = variable->data_type.function_member.function;
  return function;
}

static void generate_malloc_expression(CyVM* vm, MIR_reg_t dest, MIR_op_t size)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->malloc.proto),
                                    MIR_new_ref_op(vm->ctx, vm->malloc.func),
                                    MIR_new_reg_op(vm->ctx, dest), size));
}

static void generate_malloc_atomic_expression(CyVM* vm, MIR_reg_t dest, MIR_op_t size)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->malloc_atomic.proto),
                                    MIR_new_ref_op(vm->ctx, vm->malloc_atomic.func),
                                    MIR_new_reg_op(vm->ctx, dest), size));
}

static void generate_realloc_expression(CyVM* vm, MIR_op_t dest, MIR_op_t ptr, MIR_op_t size)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->realloc.proto),
                                    MIR_new_ref_op(vm->ctx, vm->realloc.func), dest, ptr, size));
}

static void generate_string_literal_expression(CyVM* vm, MIR_op_t dest, const char* literal,
                                               int length)
{
  if (length == -1)
    length = strlen(literal);

  Strbuf key = { .data = literal, .length = length };
  MIR_item_t value = map_get_strbuf_mir_item(&vm->string_constants, &key);

  if (!value)
  {
    uintptr_t size = sizeof(CyString) + length + 1;
    CyString* string = memory_alloc(size);
    string->length = length;
    string->data[length] = '\0';
    memcpy(string->data, literal, length);

    const char* name = memory_sprintf("string.%d", map_size_strbuf_mir_item(&vm->string_constants));
    value = MIR_new_data(vm->ctx, name, MIR_T_U8, size, string);

    Strbuf* key = ALLOC(Strbuf);
    key->data = literal;
    key->length = length;
    map_put_strbuf_mir_item(&vm->string_constants, key, value);
  }

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, data_type_to_mov_type(DATA_TYPE(TYPE_STRING)), dest,
                               MIR_new_ref_op(vm->ctx, value)));
}

static void generate_panic(CyVM* vm, const char* what, Token token)
{
  MIR_append_insn(
    vm->ctx, vm->function,
    generate_debug_info(vm, token,
                        MIR_new_call_insn(vm->ctx, 6, MIR_new_ref_op(vm->ctx, vm->panic.proto),
                                          MIR_new_ref_op(vm->ctx, vm->panic.func),
                                          MIR_new_int_op(vm->ctx, (uint64_t)vm),
                                          MIR_new_int_op(vm->ctx, (uint64_t)what),
                                          MIR_new_int_op(vm->ctx, (uint64_t)0),
                                          MIR_new_int_op(vm->ctx, (uint64_t)0))));
}

static MIR_op_t generate_array_length_op(CyVM* vm, MIR_reg_t ptr)
{
  return MIR_new_mem_op(vm->ctx, MIR_T_U32, 0, ptr, 0, 1);
}

static MIR_op_t generate_array_capacity_op(CyVM* vm, MIR_reg_t ptr)
{
  return MIR_new_mem_op(vm->ctx, MIR_T_U32, sizeof(unsigned int), ptr, 0, 1);
}

static MIR_op_t generate_array_data_op(CyVM* vm, MIR_reg_t ptr)
{
  return MIR_new_mem_op(vm->ctx, MIR_T_I64, sizeof(unsigned int) + sizeof(unsigned int), ptr, 0, 1);
}

static MIR_op_t generate_string_length_op(CyVM* vm, MIR_reg_t base)
{
  return MIR_new_mem_op(vm->ctx, MIR_T_I32, 0, base, 0, 1);
}

static MIR_op_t generate_string_at_op(CyVM* vm, MIR_reg_t base, MIR_reg_t index)
{
  return MIR_new_mem_op(vm->ctx, MIR_T_U8, sizeof(unsigned int), base, index, 1);
}

static MIR_op_t generate_object_field_op(CyVM* vm, VarStmt* field, MIR_reg_t ptr)
{
  return MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(field->data_type), field->offset, ptr,
                        0, 1);
}

static void generate_default_array_initialization(CyVM* vm, MIR_reg_t dest)
{
  generate_malloc_expression(vm, dest, MIR_new_int_op(vm->ctx, sizeof(CyArray)));

  MIR_append_insn(
    vm->ctx, vm->function,
    MIR_new_insn(vm->ctx, MIR_MOV, generate_array_length_op(vm, dest), MIR_new_int_op(vm->ctx, 0)));

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_MOV, generate_array_capacity_op(vm, dest),
                               MIR_new_int_op(vm->ctx, 0)));

  MIR_append_insn(
    vm->ctx, vm->function,
    MIR_new_insn(vm->ctx, MIR_MOV, generate_array_data_op(vm, dest), MIR_new_int_op(vm->ctx, 0)));
}

static Function generate_function_wrapper(CyVM* vm, MIR_func_t func, bool use_pointer)
{
  char name[512];
  snprintf(name, sizeof(name), "%s.wrapper", func->name);

  char proto_name[512];
  snprintf(proto_name, sizeof(proto_name), "%s.wrapper.proto", func->name);

  MIR_item_t previous_function = vm->function;
  MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
  MIR_set_curr_func(vm->ctx, NULL);

  MIR_item_t function =
    MIR_new_func_arr(vm->ctx, name, func->nres, func->res_types, func->nargs, func->vars->varr);
  MIR_item_t proto = MIR_new_proto_arr(vm->ctx, proto_name, func->nres, func->res_types,
                                       func->nargs, func->vars->varr);
  vm->function = function;

  {
    MIR_reg_t new = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_ALLOCA, MIR_new_reg_op(vm->ctx, new),
                                 MIR_new_int_op(vm->ctx, sizeof(jmp_buf))));

    MIR_reg_t old = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->push_jmp.proto),
                        MIR_new_ref_op(vm->ctx, vm->push_jmp.func), MIR_new_reg_op(vm->ctx, old),
                        MIR_new_int_op(vm->ctx, (uint64_t)vm), MIR_new_reg_op(vm->ctx, new)));

    MIR_reg_t result = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->set_jmp.proto),
                                      MIR_new_ref_op(vm->ctx, vm->set_jmp.func),
                                      MIR_new_reg_op(vm->ctx, result),
                                      MIR_new_reg_op(vm->ctx, new)));

    MIR_reg_t return_value = 0;
    if (func->nres)
    {
      return_value = _MIR_new_temp_reg(vm->ctx, sized_mir_type_to_mir_type(*func->res_types),
                                       vm->function->u.func);

      MIR_op_t return_op;
      if (*func->res_types == MIR_T_F)
        return_op = MIR_new_float_op(vm->ctx, 0.0);
      else if (*func->res_types == MIR_T_D)
        return_op = MIR_new_double_op(vm->ctx, 0.0);
      else
        return_op = MIR_new_int_op(vm->ctx, 0);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, sized_mir_type_to_mov_type(*func->res_types),
                                   MIR_new_reg_op(vm->ctx, return_value), return_op));
    }

    MIR_label_t exit_label = MIR_new_label(vm->ctx);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_BT, MIR_new_label_op(vm->ctx, exit_label),
                                 MIR_new_reg_op(vm->ctx, result)));

    {
      const int offset = 2 + (func->nres ? 1 : 0);
      const int count = func->nargs + offset;

      MIR_op_t* arguments = alloca(sizeof(MIR_op_t) * count);
      arguments[0] = MIR_new_ref_op(vm->ctx, proto);
      arguments[1] = use_pointer ? MIR_new_int_op(vm->ctx, (int64_t)func->machine_code)
                                 : MIR_new_ref_op(vm->ctx, func->func_item);

      if (func->nres)
        arguments[2] = MIR_new_reg_op(vm->ctx, return_value);

      for (uint32_t i = 0; i < func->nargs; i++)
      {
        MIR_reg_t n = MIR_reg(vm->ctx, func->vars->varr[i].name, vm->function->u.func);
        arguments[offset + i] = MIR_new_reg_op(vm->ctx, n);
      }

      MIR_append_insn(vm->ctx, vm->function, MIR_new_insn_arr(vm->ctx, MIR_CALL, count, arguments));
    }

    MIR_append_insn(vm->ctx, vm->function, exit_label);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->pop_jmp.proto),
                                      MIR_new_ref_op(vm->ctx, vm->pop_jmp.func),
                                      MIR_new_int_op(vm->ctx, (uint64_t)vm),
                                      MIR_new_reg_op(vm->ctx, old)));

    if (func->nres)
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, return_value)));
    else
      MIR_append_insn(vm->ctx, vm->function, MIR_new_ret_insn(vm->ctx, 0));
  }

  MIR_finish_func(vm->ctx);
  MIR_set_curr_func(vm->ctx, previous_func);

  vm->function = previous_function;

  return (Function){ .func = function, .proto = proto };
}

static Function* generate_array_push_function(CyVM* vm, DataType data_type,
                                              DataType element_data_type)
{
  const char* name = data_type_to_sized_mir_type_string(vm, "array.push", element_data_type);

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_VOID));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) },
      { .name = "value", .size = 0, .type = data_type_to_sized_mir_type(element_data_type) }
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t value = MIR_reg(vm->ctx, "value", vm->function->u.func);

    MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                 generate_array_data_op(vm, ptr)));

    MIR_reg_t array_length = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_length),
                                 generate_array_length_op(vm, ptr)));

    MIR_reg_t array_capacity = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_capacity),
                                 generate_array_capacity_op(vm, ptr)));

    {
      MIR_label_t push_label = MIR_new_label(vm->ctx);
      MIR_label_t update_label = MIR_new_label(vm->ctx);
      MIR_label_t empty_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UBLTS, MIR_new_label_op(vm->ctx, push_label),
                                   MIR_new_reg_op(vm->ctx, array_length),
                                   MIR_new_reg_op(vm->ctx, array_capacity)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BEQS, MIR_new_label_op(vm->ctx, empty_label),
                                   MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_LSH, MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_int_op(vm->ctx, 1)));

      MIR_reg_t new_size = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UMULOS, MIR_new_reg_op(vm->ctx, new_size),
                                   MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_int_op(vm->ctx, size_data_type(element_data_type))));

      generate_realloc_expression(vm, MIR_new_reg_op(vm->ctx, array_ptr),
                                  MIR_new_reg_op(vm->ctx, array_ptr),
                                  MIR_new_reg_op(vm->ctx, new_size));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, update_label)));

      MIR_append_insn(vm->ctx, vm->function, empty_label);

      uint64_t ARRAY_INITIAL_SIZE = 4;

      if (data_type_is_pointer(element_data_type))
        generate_malloc_expression(
          vm, array_ptr,
          MIR_new_int_op(vm->ctx, ARRAY_INITIAL_SIZE * size_data_type(element_data_type)));
      else
        generate_malloc_atomic_expression(
          vm, array_ptr,
          MIR_new_int_op(vm->ctx, ARRAY_INITIAL_SIZE * size_data_type(element_data_type)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_int_op(vm->ctx, ARRAY_INITIAL_SIZE)));

      MIR_append_insn(vm->ctx, vm->function, update_label);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_data_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, array_ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_capacity_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, array_capacity)));

      MIR_append_insn(vm->ctx, vm->function, push_label);
    }

    {
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    array_ptr, array_length, size_data_type(element_data_type)),
                     MIR_new_reg_op(vm->ctx, value)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADDS, generate_array_length_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, array_length),
                                   MIR_new_int_op(vm->ctx, 1)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_push_string_function(CyVM* vm, DataType data_type)
{
  const char* name = "array.pushString";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_VOID));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) },
      { .name = "value", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) }
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t value = MIR_reg(vm->ctx, "value", vm->function->u.func);

    MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                 generate_array_data_op(vm, ptr)));

    MIR_reg_t array_length = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_length),
                                 generate_array_length_op(vm, ptr)));

    MIR_reg_t array_capacity = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_capacity),
                                 generate_array_capacity_op(vm, ptr)));

    MIR_reg_t string_length = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, string_length),
                                 generate_string_length_op(vm, value)));

    MIR_reg_t needed_capacity = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_ADDS, MIR_new_reg_op(vm->ctx, needed_capacity),
                                 MIR_new_reg_op(vm->ctx, array_length),
                                 MIR_new_reg_op(vm->ctx, string_length)));

    {
      MIR_label_t push_label = MIR_new_label(vm->ctx);
      MIR_label_t update_label = MIR_new_label(vm->ctx);
      MIR_label_t empty_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UBLES, MIR_new_label_op(vm->ctx, push_label),
                                   MIR_new_reg_op(vm->ctx, needed_capacity),
                                   MIR_new_reg_op(vm->ctx, array_capacity)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BF, MIR_new_label_op(vm->ctx, empty_label),
                                   MIR_new_reg_op(vm->ctx, array_capacity)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_LSH, MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_reg_op(vm->ctx, string_length)));

      generate_realloc_expression(vm, MIR_new_reg_op(vm->ctx, array_ptr),
                                  MIR_new_reg_op(vm->ctx, array_ptr),
                                  MIR_new_reg_op(vm->ctx, array_capacity));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, update_label)));

      MIR_append_insn(vm->ctx, vm->function, empty_label);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_capacity),
                                   MIR_new_reg_op(vm->ctx, string_length)));

      generate_malloc_atomic_expression(vm, array_ptr, MIR_new_reg_op(vm->ctx, array_capacity));

      MIR_append_insn(vm->ctx, vm->function, update_label);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_data_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, array_ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_capacity_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, array_capacity)));

      MIR_append_insn(vm->ctx, vm->function, push_label);
    }

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, value),
                                   MIR_new_reg_op(vm->ctx, value),
                                   MIR_new_int_op(vm->ctx, sizeof(unsigned int))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, array_ptr),
                                   MIR_new_reg_op(vm->ctx, array_ptr),
                                   MIR_new_reg_op(vm->ctx, array_length)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->memcpy.proto),
                                        MIR_new_ref_op(vm->ctx, vm->memcpy.func),
                                        MIR_new_reg_op(vm->ctx, array_ptr),
                                        MIR_new_reg_op(vm->ctx, value),
                                        MIR_new_reg_op(vm->ctx, string_length)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_length_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, needed_capacity)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_pop_function(CyVM* vm, DataType data_type)
{
  DataType element_data_type = array_data_type_element(data_type);
  const char* name = data_type_to_sized_mir_type_string(vm, "array.pop", element_data_type);

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(element_data_type);
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) }
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);

    {
      MIR_label_t finish_label = MIR_new_label(vm->ctx);
      MIR_label_t panic_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BEQS, MIR_new_label_op(vm->ctx, panic_label),
                                   generate_array_length_op(vm, ptr), MIR_new_int_op(vm->ctx, 0)));

      MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                   generate_array_data_op(vm, ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_SUBS, generate_array_length_op(vm, ptr),
                                   generate_array_length_op(vm, ptr), MIR_new_int_op(vm->ctx, 1)));

      MIR_reg_t index = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, index),
                                   generate_array_length_op(vm, ptr)));

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_ret_insn(vm->ctx, 1,
                         MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                        array_ptr, index, size_data_type(element_data_type))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, finish_label)));

      MIR_append_insn(vm->ctx, vm->function, panic_label);

      generate_panic(vm, "Out of bounds access.", TOKEN_EMPTY());

      MIR_append_insn(vm->ctx, vm->function, finish_label);
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_to_string_function(CyVM* vm, DataType data_type)
{
  const char* name = "array.toString";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    DataType return_data_type = DATA_TYPE(TYPE_STRING);

    MIR_type_t return_type = data_type_to_sized_mir_type(return_data_type);
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) }
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);

    {
      MIR_reg_t string_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_reg_t size = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_int_op(vm->ctx, sizeof(unsigned int) + 1),
                                   generate_array_length_op(vm, ptr)));

      generate_malloc_atomic_expression(vm, string_ptr, MIR_new_reg_op(vm->ctx, size));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, size),
                                   generate_array_length_op(vm, ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(return_data_type),
                                   generate_string_at_op(vm, string_ptr, size),
                                   MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_string_length_op(vm, string_ptr),
                                   generate_array_length_op(vm, ptr)));

      MIR_reg_t dest_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, dest_ptr),
                                   MIR_new_reg_op(vm->ctx, string_ptr),
                                   MIR_new_int_op(vm->ctx, sizeof(unsigned int))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->memcpy.proto),
                        MIR_new_ref_op(vm->ctx, vm->memcpy.func), MIR_new_reg_op(vm->ctx, dest_ptr),
                        generate_array_data_op(vm, ptr), generate_array_length_op(vm, ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, string_ptr)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_clear_function(CyVM* vm, DataType data_type)
{
  const char* name = "array.clear";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_VOID));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) }
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_length_op(vm, ptr),
                                   MIR_new_int_op(vm->ctx, 0)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_remove_function(CyVM* vm, DataType data_type)
{
  DataType element_data_type = array_data_type_element(data_type);
  const char* name = data_type_to_sized_mir_type_string(vm, "array.remove", element_data_type);

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(element_data_type);
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) },
      { .name = "index", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t index = MIR_reg(vm->ctx, "index", vm->function->u.func);

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, ptr),
                                   MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index),
                                   generate_array_length_op(vm, ptr)));

      MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                   generate_array_data_op(vm, ptr)));

      MIR_reg_t value = _MIR_new_temp_reg(
        vm->ctx, sized_mir_type_to_mir_type(data_type_to_sized_mir_type(element_data_type)),
        vm->function->u.func);

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_reg_op(vm->ctx, value),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    array_ptr, index, size_data_type(element_data_type))));

      MIR_reg_t size = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, index),
                                   MIR_new_reg_op(vm->ctx, index), MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_SUB, MIR_new_reg_op(vm->ctx, size),
                                   generate_array_length_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, index)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MUL, MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_int_op(vm->ctx, size_data_type(element_data_type))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MUL, MIR_new_reg_op(vm->ctx, index),
                                   MIR_new_reg_op(vm->ctx, index),
                                   MIR_new_int_op(vm->ctx, size_data_type(element_data_type))));

      MIR_reg_t sub_array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, sub_array_ptr),
                                   MIR_new_reg_op(vm->ctx, array_ptr),
                                   MIR_new_reg_op(vm->ctx, index)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_SUB, MIR_new_reg_op(vm->ctx, array_ptr),
                                   MIR_new_reg_op(vm->ctx, sub_array_ptr),
                                   MIR_new_int_op(vm->ctx, size_data_type(element_data_type))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->memmove.proto),
                                        MIR_new_ref_op(vm->ctx, vm->memmove.func),
                                        MIR_new_reg_op(vm->ctx, array_ptr),
                                        MIR_new_reg_op(vm->ctx, sub_array_ptr),
                                        MIR_new_reg_op(vm->ctx, size)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_SUB, generate_array_length_op(vm, ptr),
                                   generate_array_length_op(vm, ptr), MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, value)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_array_reserve_function(CyVM* vm, DataType data_type)
{
  const char* name = memory_sprintf("array.reserve.%s", data_type_to_string(data_type));

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    DataType element_data_type = array_data_type_element(data_type);

    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_VOID));
    ArrayMIR_var_t params;
    array_init(&params);

    MIR_var_t this = { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) };
    array_add(&params, this);

    for (int i = 0; i < *data_type.array.count; i++)
    {
      MIR_var_t n = { .name = memory_sprintf("n.%d", i),
                      .type = data_type_to_sized_mir_type(data_type) };
      array_add(&params, n);
    }

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, params.size, params.elems);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      params.size, params.elems);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t n = MIR_reg(vm->ctx, "n.0", vm->function->u.func);
    MIR_reg_t data_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      MIR_label_t continue_label = MIR_new_label(vm->ctx);
      MIR_label_t panic_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BLTS, MIR_new_label_op(vm->ctx, panic_label),
                                   MIR_new_reg_op(vm->ctx, n), MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));

      MIR_append_insn(vm->ctx, vm->function, panic_label);

      generate_panic(vm, "Invalid reservation amount.", TOKEN_EMPTY());

      MIR_append_insn(vm->ctx, vm->function, continue_label);
    }

    {
      MIR_reg_t size = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MUL, MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_reg_op(vm->ctx, n),
                                   MIR_new_int_op(vm->ctx, size_data_type(element_data_type))));

      if (data_type_is_pointer(element_data_type))
        generate_malloc_expression(vm, data_ptr, MIR_new_reg_op(vm->ctx, size));
      else
        generate_malloc_atomic_expression(vm, data_ptr, MIR_new_reg_op(vm->ctx, size));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_data_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, data_ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_length_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, n)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_array_capacity_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, n)));
    }

    {
      MIR_reg_t i = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 0)));

      MIR_label_t break_label = MIR_new_label(vm->ctx);
      MIR_label_t continue_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function, continue_label);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BGE, MIR_new_label_op(vm->ctx, break_label),
                                   MIR_new_reg_op(vm->ctx, i), MIR_new_reg_op(vm->ctx, n)));

      MIR_reg_t dest =
        _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(element_data_type), vm->function->u.func);
      generate_default_initialization(vm, dest, element_data_type);

      if (element_data_type.type == TYPE_ARRAY)
      {
        Function* function = generate_array_reserve_function(vm, element_data_type);

        ArrayMIR_op_t arguments;
        array_init(&arguments);
        array_add(&arguments, MIR_new_ref_op(vm->ctx, function->proto));
        array_add(&arguments, MIR_new_ref_op(vm->ctx, function->func));
        array_add(&arguments, MIR_new_reg_op(vm->ctx, dest));

        for (int i = 1; i < *data_type.array.count; i++)
        {
          MIR_reg_t n = MIR_reg(vm->ctx, memory_sprintf("n.%d", i), vm->function->u.func);
          array_add(&arguments, MIR_new_reg_op(vm->ctx, n));
        }

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn_arr(vm->ctx, MIR_INLINE, arguments.size, arguments.elems));
      }

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    data_ptr, i, size_data_type(element_data_type)),
                     MIR_new_reg_op(vm->ctx, dest)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, i),
                                   MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 1)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));
      MIR_append_insn(vm->ctx, vm->function, break_label);
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_begin_intrinsic(CyVM* vm, MIR_reg_t dest)
{
  MIR_append_insn(
    vm->ctx, vm->function,
    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));
}

static Function* generate_begin_function(CyVM* vm)
{
  const char* name = "string/array.begin";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_ARRAY)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t result = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      generate_begin_intrinsic(vm, result);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, result)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_next_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_ADDS, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, argument), MIR_new_int_op(vm->ctx, 1)));
}

static Function* generate_next_function(CyVM* vm)
{
  const char* name = "string/array.next";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_ARRAY)) },
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_next_intrinsic(vm, input, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_array_has_next_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t ptr,
                                              MIR_reg_t index)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_LTS, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, index), generate_array_length_op(vm, ptr)));
}

static Function* generate_array_has_next_function(CyVM* vm)
{
  const char* name = "array.has_next";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_BOOL));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_ARRAY)) },
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_array_has_next_intrinsic(vm, input, ptr, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_string_has_next_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t ptr,
                                               MIR_reg_t index)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_LTS, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, index), generate_string_length_op(vm, ptr)));
}

static Function* generate_string_has_next_function(CyVM* vm)
{
  const char* name = "string.has_next";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_BOOL));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) },
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_string_has_next_intrinsic(vm, input, ptr, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_int_hash_function(CyVM* vm)
{
  const char* name = "int.hash";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_UNSIGNED_LONG));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UEXT32, MIR_new_reg_op(vm->ctx, input),
                                   MIR_new_reg_op(vm->ctx, input)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_long_hash_function(CyVM* vm)
{
  const char* name = "long.hash";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_UNSIGNED_LONG));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_LONG)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_float_hash_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BITCAST_F2I, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, argument)));
}

static Function* generate_float_hash_function(CyVM* vm)
{
  const char* name = "float.hash";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_UNSIGNED_LONG));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_FLOAT)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);
    MIR_reg_t result = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      generate_float_hash_intrinsic(vm, result, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, result)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_double_hash_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BITCAST_D2I, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, argument)));
}

static Function* generate_double_hash_function(CyVM* vm)
{
  const char* name = "double.hash";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_UNSIGNED_LONG));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_DOUBLE)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);
    MIR_reg_t result = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      generate_double_hash_intrinsic(vm, result, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, result)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_float_sqrt_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_FSQRT, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, argument)));
}

static Function* generate_float_sqrt_function(CyVM* vm)
{
  const char* name = "float.sqrt";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_FLOAT));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_FLOAT)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_float_sqrt_intrinsic(vm, input, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_double_sqrt_intrinsic(CyVM* vm, MIR_reg_t dest, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_DSQRT, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, argument)));
}

static Function* generate_double_sqrt_function(CyVM* vm)
{
  const char* name = "double.sqrt";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_DOUBLE));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_DOUBLE)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_double_sqrt_intrinsic(vm, input, input);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, input)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_panic_intrinsic(CyVM* vm, Token token, MIR_reg_t argument)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, argument),
                               MIR_new_reg_op(vm->ctx, argument),
                               MIR_new_int_op(vm->ctx, sizeof(unsigned int))));

  MIR_append_insn(vm->ctx, vm->function,
                  generate_debug_info(
                    vm, token,
                    MIR_new_call_insn(
                      vm->ctx, 6, MIR_new_ref_op(vm->ctx, vm->panic.proto),
                      MIR_new_ref_op(vm->ctx, vm->panic.func),
                      MIR_new_int_op(vm->ctx, (uint64_t)vm), MIR_new_reg_op(vm->ctx, argument),
                      MIR_new_int_op(vm->ctx, (uint64_t)0), MIR_new_int_op(vm->ctx, (uint64_t)0))));
}

static Function* generate_panic_function(CyVM* vm)
{
  const char* name = "panic.internal";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = MIR_T_UNDEF;
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    MIR_reg_t input = MIR_reg(vm->ctx, "input", vm->function->u.func);

    {
      generate_panic_intrinsic(vm, (Token){ 0 }, input);
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static uint64_t string_hash(CyString* n)
{
  uint64_t hash = 14695981039346656037ULL;
  for (int i = 0; i < n->length; i++)
  {
    hash ^= (unsigned char)n->data[i];
    hash *= 1099511628211ULL;
  }

  return hash;
}

static int string_index_of(CyString* haystack, CyString* needle)
{
  if (needle->length == 0)
    return 0;

  for (int i = 0; i <= haystack->length - needle->length; i++)
  {
    bool match = true;

    for (int j = 0; j < needle->length; j++)
    {
      if (haystack->data[i + j] != needle->data[j])
      {
        match = false;
        break;
      }
    }

    if (match)
      return i;
  }

  return -1;
}

static int string_count(CyString* haystack, CyString* needle)
{
  if (needle->length == 0)
    return haystack->length + 1;

  int count = 0;

  for (int i = 0; i <= haystack->length - needle->length; i++)
  {
    bool match = true;

    for (int j = 0; j < needle->length; j++)
    {
      if (haystack->data[i + j] != needle->data[j])
      {
        match = false;
        break;
      }
    }

    if (match)
    {
      count++;
      i += needle->length - 1;
    }
  }

  return count;
}

static CyString* string_replace(CyString* input, CyString* old, CyString* new)
{
  if (old == new)
    return input;

  int count = string_count(input, old);
  if (count == 0)
    return input;

  int length = input->length + count * (new->length - old->length);

  CyString* result = GC_malloc_atomic(sizeof(CyString) + length + 1);
  result->length = length;
  result->data[length] = '\0';

  if (old->length > 0)
  {
    for (int i = 0, k = 0; i < input->length;)
    {
      bool match = true;

      for (int j = 0; j < old->length; j++)
      {
        if (i + j >= input->length || input->data[i + j] != old->data[j])
        {
          match = false;
          break;
        }
      }

      if (match)
      {
        for (int j = 0; j < new->length; j++)
          result->data[k + j] = new->data[j];

        i += old->length;
        k += new->length;
      }
      else
      {
        result->data[k] = input->data[i];

        i++;
        k++;
      }
    }
  }
  else
  {
    for (int i = 0, k = 0; i <= input->length;)
    {
      for (int j = 0; j < new->length; j++)
        result->data[k + j] = new->data[j];

      if (i < input->length)
      {
        k += new->length;
        result->data[k] = input->data[i];
      }

      k++;
      i++;
    }
  }

  return result;
}

static CyString* string_trim(CyString* input)
{
  if (!input->length)
    return input;

  int start = 0;
  int end = input->length - 1;

  while (start < input->length && isspace(input->data[start]))
    start++;

  while (end >= start && isspace(input->data[end]))
    end--;

  int length = end - start + 1;

  CyString* result = GC_malloc_atomic(sizeof(CyString) + length + 1);
  result->length = length;
  result->data[length] = '\0';

  for (int i = start, j = 0; i <= end; i++, j++)
    result->data[j] = input->data[i];

  return result;
}

static int string_starts_with(CyString* input, CyString* target)
{
  if (target->length == 0)
    return true;

  if (input->length < target->length)
    return false;

  for (int i = 0; i < target->length; i++)
  {
    if (input->data[i] != target->data[i])
      return false;
  }

  return true;
}

static int string_ends_with(CyString* input, CyString* target)
{
  if (target->length == 0)
    return true;

  if (input->length < target->length)
    return false;

  for (int i = 0; i < target->length; i++)
  {
    if (input->data[input->length - 1 - i] != target->data[target->length - 1 - i])
      return false;
  }

  return true;
}

static int string_contains(CyString* input, CyString* target)
{
  return string_index_of(input, target) != -1;
}

static CyArray* string_split(CyString* input, CyString* delim)
{
  if (delim->length == 0)
  {
    CyArray* result = GC_malloc(sizeof(CyArray));
    result->length = input->length;
    result->capacity = input->length;
    result->data = GC_malloc(sizeof(CyString*) * input->length);

    CyString** data = result->data;

    for (int i = 0; i < input->length; i++)
    {
      CyString* item = GC_malloc_atomic(sizeof(CyString) + 1 + 1);
      item->length = 1;
      item->data[0] = input->data[i];
      item->data[1] = '\0';

      *data = item;
      data += 1;
    }

    return result;
  }
  else
  {
    int count = string_count(input, delim) + 1;

    CyArray* result = GC_malloc(sizeof(CyArray));
    result->length = count;
    result->capacity = count;
    result->data = GC_malloc(sizeof(CyString*) * count);

    CyString** data = result->data;

    int current = 0;
    int previous = 0;

    while (current <= input->length - delim->length)
    {
      bool match = true;

      for (int j = 0; j < delim->length; j++)
      {
        if (input->data[current + j] != delim->data[j])
        {
          match = false;
          break;
        }
      }

      if (match)
      {
        const int length = current - previous;

        CyString* item = GC_malloc_atomic(sizeof(CyString) + length + 1);
        item->length = length;
        item->data[length] = '\0';
        memcpy(item->data, input->data + previous, length);

        *data = item;
        data += 1;

        current += delim->length;
        previous = current;
      }
      else
      {
        current++;
      }
    }

    const int length = input->length - previous;

    CyString* item = GC_malloc_atomic(sizeof(CyString) + length + 1);
    item->length = length;
    item->data[length] = '\0';
    memcpy(item->data, input->data + previous, length);

    *data = item;
    data += 1;

    return result;
  }
}

static CyString* string_join(CyArray* input, CyString* delim)
{
  if (input->length == 0)
  {
    CyString* result = GC_malloc_atomic(sizeof(CyString) + 1);
    result->length = 0;
    result->data[result->length] = '\0';

    return result;
  }

  CyString** data = (CyString**)input->data;

  int length = delim->length * (input->length - 1);
  for (int i = 0; i < input->length; i++)
    length += data[i]->length;

  CyString* result = GC_malloc_atomic(sizeof(CyString) + length + 1);
  result->length = length;
  result->data[length] = '\0';

  for (int i = 0, k = 0; i < input->length; i++)
  {
    CyString* item = data[i];
    memcpy((char*)result->data + k, item->data, item->length);

    k += item->length;

    if (i != input->length - 1)
    {
      memcpy((char*)result->data + k, delim->data, delim->length);

      k += delim->length;
    }
  }

  return result;
}

static CyArray* string_to_array(CyString* input)
{
  CyArray* result = GC_malloc(sizeof(CyArray));
  result->length = input->length;
  result->capacity = input->length;
  result->data = GC_malloc_atomic(sizeof(char) * input->length);

  memcpy(result->data, input->data, input->length);

  return result;
}

static CyString* string_pad(CyString* input, int pad)
{
  const int length = pad + input->length;

  CyString* result = GC_malloc_atomic(sizeof(CyString) + length + 1);
  result->length = length;
  result->data[length] = '\0';

  for (int i = 0; i < pad; i++)
    result->data[i] = ' ';

  for (int i = 0; i < input->length; i++)
    result->data[pad + i] = input->data[i];

  return result;
}

static Function* generate_string_pad_function(CyVM* vm)
{
  const char* name = "string.pad";

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING));
    MIR_var_t params[] = {
      { .name = "input", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) },
      { .name = "pad", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
    };

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_import(vm->ctx, name);

    MIR_load_external(vm->ctx, name, (uintptr_t)string_pad);
    map_put_function(&vm->functions, name, function);
  }

  return function;
}

static Function* generate_string_concat_function(CyVM* vm, int count)
{
  assert(count >= 2);

  const char* name = count == 2 ? "string.concat" : memory_sprintf("string.concat.%d", count);

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING));

    ArrayMIR_var_t params;
    array_init(&params);

    for (int i = 0; i < count; i++)
    {
      MIR_var_t param;
      param.name = memory_sprintf("n.%d", i);
      param.type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING));

      array_add(&params, param);
    }

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, params.size, params.elems);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      params.size, params.elems);
    vm->function = function->func;

    MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_reg_t size = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      for (int i = 0; i < count; i++)
      {
        MIR_reg_t n_ptr = MIR_reg(vm->ctx, params.elems[i].name, vm->function->u.func);
        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, size),
                                     i == 0 ? MIR_new_int_op(vm->ctx, sizeof(unsigned int) + 1)
                                            : MIR_new_reg_op(vm->ctx, size),
                                     generate_string_length_op(vm, n_ptr)));
      }

      generate_malloc_atomic_expression(vm, ptr, MIR_new_reg_op(vm->ctx, size));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_SUB, MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_reg_op(vm->ctx, size),
                                   MIR_new_int_op(vm->ctx, sizeof(unsigned int) + 1)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, generate_string_length_op(vm, ptr),
                                   MIR_new_reg_op(vm->ctx, size)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(DATA_TYPE(TYPE_STRING)),
                                   generate_string_at_op(vm, ptr, size),
                                   MIR_new_int_op(vm->ctx, 0)));
    }

    {
      MIR_reg_t dest_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, dest_ptr),
                                   MIR_new_reg_op(vm->ctx, ptr),
                                   MIR_new_int_op(vm->ctx, sizeof(unsigned int))));

      for (int i = 0; i < count; i++)
      {
        MIR_reg_t n_ptr = MIR_reg(vm->ctx, params.elems[i].name, vm->function->u.func);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, size),
                                     generate_string_length_op(vm, n_ptr)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, n_ptr),
                                     MIR_new_reg_op(vm->ctx, n_ptr),
                                     MIR_new_int_op(vm->ctx, sizeof(unsigned int))));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->memcpy.proto),
                                          MIR_new_ref_op(vm->ctx, vm->memcpy.func),
                                          MIR_new_reg_op(vm->ctx, dest_ptr),
                                          MIR_new_reg_op(vm->ctx, n_ptr),
                                          MIR_new_reg_op(vm->ctx, size)));

        if (i + 1 != count)
        {
          MIR_append_insn(vm->ctx, vm->function,
                          MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, dest_ptr),
                                       MIR_new_reg_op(vm->ctx, dest_ptr),
                                       MIR_new_reg_op(vm->ctx, size)));
        }
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, ptr)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_default_initialization(CyVM* vm, MIR_reg_t dest, DataType data_type)
{
  switch (data_type.type)
  {
  case TYPE_ANY:
  case TYPE_FUNCTION_POINTER:
  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
  case TYPE_LONG:
  case TYPE_UNSIGNED_LONG:
  case TYPE_CHAR:
  case TYPE_BOOL:
  case TYPE_NULL:
  case TYPE_OBJECT:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));
    return;
  case TYPE_FLOAT:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_float_op(vm->ctx, 0.0)));
    return;
  case TYPE_DOUBLE:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_double_op(vm->ctx, 0.0)));
    return;
  case TYPE_STRING:
    generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, dest), "", 0);
    return;
  case TYPE_ARRAY:
    generate_default_array_initialization(vm, dest);
    return;
  default:
    UNREACHABLE("Unexpected default initializer");
  }
}

static bool generate_function_internal_intrinsic(CyVM* vm, MIR_reg_t dest, CallExpr* expression)
{
  DataType data_type = expression->callee_data_type;
  assert(data_type.type == TYPE_FUNCTION_INTERNAL);

  const char* name = data_type.function_internal.name;
  if (strcmp(name, "float.sqrt") == 0)
  {
    generate_expression(vm, dest, array_at(&expression->arguments, 0));
    generate_float_sqrt_intrinsic(vm, dest, dest);

    return true;
  }
  else if (strcmp(name, "double.sqrt") == 0)
  {
    generate_expression(vm, dest, array_at(&expression->arguments, 0));
    generate_double_sqrt_intrinsic(vm, dest, dest);

    return true;
  }
  else if (strcmp(name, "int.hash") == 0)
  {
    generate_expression(vm, dest, array_at(&expression->arguments, 0));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_UEXT32, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, dest)));

    return true;
  }
  else if (strcmp(name, "long.hash") == 0)
  {
    generate_expression(vm, dest, array_at(&expression->arguments, 0));

    return true;
  }
  else if (strcmp(name, "float.hash") == 0)
  {
    MIR_reg_t argument = _MIR_new_temp_reg(vm->ctx, MIR_T_F, vm->function->u.func);
    generate_expression(vm, argument, array_at(&expression->arguments, 0));
    generate_float_hash_intrinsic(vm, dest, argument);

    return true;
  }
  else if (strcmp(name, "double.hash") == 0)
  {
    MIR_reg_t argument = _MIR_new_temp_reg(vm->ctx, MIR_T_D, vm->function->u.func);
    generate_expression(vm, argument, array_at(&expression->arguments, 0));
    generate_double_hash_intrinsic(vm, dest, argument);

    return true;
  }
  else if (strcmp(name, "array.begin") == 0 || strcmp(name, "string.begin") == 0)
  {
    generate_begin_intrinsic(vm, dest);

    return true;
  }
  else if (strcmp(name, "array.next") == 0 || strcmp(name, "string.next") == 0)
  {
    generate_expression(vm, dest, array_at(&expression->arguments, 1));
    generate_next_intrinsic(vm, dest, dest);

    return true;
  }
  else if (strcmp(name, "array.has_next") == 0)
  {
    MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    generate_expression(vm, ptr, array_at(&expression->arguments, 0));

    MIR_reg_t index = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    generate_expression(vm, index, array_at(&expression->arguments, 1));

    generate_array_has_next_intrinsic(vm, dest, ptr, index);

    return true;
  }
  else if (strcmp(name, "string.has_next") == 0)
  {
    MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    generate_expression(vm, ptr, array_at(&expression->arguments, 0));

    MIR_reg_t index = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    generate_expression(vm, index, array_at(&expression->arguments, 1));

    generate_string_has_next_intrinsic(vm, dest, ptr, index);

    return true;
  }
  else if (strcmp(name, "panic") == 0)
  {
    MIR_reg_t argument = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    generate_expression(vm, argument, array_at(&expression->arguments, 0));
    generate_panic_intrinsic(vm, expression->callee_token, argument);

    return true;
  }

  return false;
}

static Function* generate_imported_function_internal(CyVM* vm, DataType data_type, uintptr_t addr)
{
  if (data_type.type == TYPE_FUNCTION_INTERNAL)
  {
    const char* name = data_type.function_internal.name;
    Function* function = map_get_function(&vm->functions, name);

    if (!function)
    {
      MIR_type_t return_type =
        data_type_to_sized_mir_type(*data_type.function_internal.return_type);

      ArrayMIR_var_t params;
      array_init(&params);

      DataType parameter_data_type;
      array_foreach(&data_type.function_internal.parameter_types, parameter_data_type)
      {
        MIR_var_t param;
        param.name = memory_sprintf("n%d", _i);
        param.size = 0;
        param.type = data_type_to_sized_mir_type(parameter_data_type);

        array_add(&params, param);
      }

      function = ALLOC(Function);
      function->proto =
        MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                          &return_type, params.size, params.elems);
      function->func = MIR_new_import(vm->ctx, name);

      MIR_load_external(vm->ctx, name, addr);
      map_put_function(&vm->functions, name, function);
    }

    return function;
  }

  UNREACHABLE("Unexpected data type for generate function internal");
}

static Function* generate_function_internal(CyVM* vm, DataType data_type)
{
  assert(data_type.type == TYPE_FUNCTION_INTERNAL);

  const char* name = data_type.function_internal.name;

  if (strcmp(name, "array.begin") == 0 || strcmp(name, "string.begin") == 0)
    return generate_begin_function(vm);
  else if (strcmp(name, "array.next") == 0 || strcmp(name, "string.next") == 0)
    return generate_next_function(vm);
  else if (strcmp(name, "array.has_next") == 0)
    return generate_array_has_next_function(vm);
  else if (strcmp(name, "string.has_next") == 0)
    return generate_string_has_next_function(vm);

  else if (strcmp(name, "panic") == 0)
    return generate_panic_function(vm);

  else if (strcmp(name, "array.push") == 0)
    return generate_array_push_function(vm,
                                        array_at(&data_type.function_internal.parameter_types, 0),
                                        array_at(&data_type.function_internal.parameter_types, 1));
  else if (strcmp(name, "array.push_string") == 0)
    return generate_array_push_string_function(
      vm, array_at(&data_type.function_internal.parameter_types, 0));
  else if (strcmp(name, "array.pop") == 0)
    return generate_array_pop_function(vm,
                                       array_at(&data_type.function_internal.parameter_types, 0));
  else if (strcmp(name, "array.to_string") == 0)
    return generate_array_to_string_function(
      vm, array_at(&data_type.function_internal.parameter_types, 0));
  else if (strcmp(name, "array.clear") == 0)
    return generate_array_clear_function(vm,
                                         array_at(&data_type.function_internal.parameter_types, 0));
  else if (strcmp(name, "array.remove") == 0)
    return generate_array_remove_function(
      vm, array_at(&data_type.function_internal.parameter_types, 0));
  else if (strcmp(name, "array.reserve") == 0)
    return generate_array_reserve_function(
      vm, array_at(&data_type.function_internal.parameter_types, 0));

  else if (strcmp(name, "int.hash") == 0)
    return generate_int_hash_function(vm);
  else if (strcmp(name, "long.hash") == 0)
    return generate_long_hash_function(vm);
  else if (strcmp(name, "float.hash") == 0)
    return generate_float_hash_function(vm);
  else if (strcmp(name, "float.sqrt") == 0)
    return generate_float_sqrt_function(vm);
  else if (strcmp(name, "double.hash") == 0)
    return generate_double_hash_function(vm);
  else if (strcmp(name, "double.sqrt") == 0)
    return generate_double_sqrt_function(vm);

  else if (strcmp(name, "string.hash") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_hash);
  else if (strcmp(name, "string.index_of") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_index_of);
  else if (strcmp(name, "string.count") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_count);
  else if (strcmp(name, "string.replace") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_replace);
  else if (strcmp(name, "string.trim") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_trim);
  else if (strcmp(name, "string.starts_with") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_starts_with);
  else if (strcmp(name, "string.ends_with") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_ends_with);
  else if (strcmp(name, "string.contains") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_contains);
  else if (strcmp(name, "string.split") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_split);
  else if (strcmp(name, "string.join") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_join);
  else if (strcmp(name, "string.to_array") == 0)
    return generate_imported_function_internal(vm, data_type, (uintptr_t)string_to_array);
  else
    UNREACHABLE("Unexpected internal function");
}

static void generate_function_pointer(CyVM* vm, MIR_reg_t dest, DataType data_type)
{
  MIR_item_t function;

  switch (data_type.type)
  {
  case TYPE_FUNCTION:
    function = data_type.function->item;
    break;
  case TYPE_FUNCTION_MEMBER:
    function = data_type.function_member.function->item;
    break;
  case TYPE_FUNCTION_INTERNAL:
    function = generate_function_internal(vm, data_type)->func;
    break;
  default:
    UNREACHABLE("Unknown function type");
  }

  if (function->item_type == MIR_func_item)
  {
    const char* name = memory_sprintf("%s.wrapper", function->u.func->name);
    Function* function_wrapper = map_get_function(&vm->functions, name);

    if (!function_wrapper)
    {
      function_wrapper = ALLOC(Function);
      *function_wrapper = generate_function_wrapper(vm, function->u.func, false);

      map_put_function(&vm->functions, name, function_wrapper);

      DLIST_REMOVE(MIR_item_t, vm->module->items, function_wrapper->func);
      DLIST_INSERT_BEFORE(MIR_item_t, vm->module->items, function, function_wrapper->func);
    }

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_ref_op(vm->ctx, function_wrapper->func)));
  }
  else
  {
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_ref_op(vm->ctx, function)));
  }
}

static void generate_group_expression(CyVM* vm, MIR_reg_t dest, GroupExpr* expression)
{
  generate_expression(vm, dest, expression->expr);
}

static void generate_literal_expression(CyVM* vm, MIR_reg_t dest, LiteralExpr* expression)
{
  switch (expression->data_type.type)
  {
  case TYPE_INTEGER:
  case TYPE_UNSIGNED_INTEGER:
  case TYPE_LONG:
  case TYPE_UNSIGNED_LONG:
  case TYPE_CHAR:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_int_op(vm->ctx, expression->integer)));
    return;
  case TYPE_FLOAT:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_float_op(vm->ctx, expression->floating)));
    return;
  case TYPE_DOUBLE:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_double_op(vm->ctx, expression->floating)));
    return;
  case TYPE_BOOL:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_int_op(vm->ctx, expression->boolean)));
    return;
  case TYPE_NULL:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));
    return;
  case TYPE_STRING:
    generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, dest), expression->string.data,
                                       expression->string.length);
    return;
  default:
    UNREACHABLE("Unhandled literal value");
  }
}

static void generate_binary_expression_function_call(CyVM* vm, MIR_reg_t dest,
                                                     BinaryExpr* expression, MIR_reg_t left,
                                                     MIR_reg_t right)
{
  MIR_insn_t insn = expression->function->data_type.type == TYPE_VOID
                      ? MIR_new_insn_arr(vm->ctx, MIR_INLINE, 4,
                                         (MIR_op_t[]){
                                           MIR_new_ref_op(vm->ctx, expression->function->proto),
                                           MIR_new_ref_op(vm->ctx, expression->function->item),
                                           MIR_new_reg_op(vm->ctx, left),
                                           MIR_new_reg_op(vm->ctx, right),
                                         })
                      : MIR_new_insn_arr(vm->ctx, MIR_INLINE, 5,
                                         (MIR_op_t[]){
                                           MIR_new_ref_op(vm->ctx, expression->function->proto),
                                           MIR_new_ref_op(vm->ctx, expression->function->item),
                                           MIR_new_reg_op(vm->ctx, dest),
                                           MIR_new_reg_op(vm->ctx, left),
                                           MIR_new_reg_op(vm->ctx, right),
                                         });

  MIR_append_insn(vm->ctx, vm->function, generate_debug_info(vm, expression->op, insn));
}

static void generate_binary_expression(CyVM* vm, MIR_reg_t dest, BinaryExpr* expression)
{
  MIR_reg_t left = 0;
  MIR_reg_t right = 0;

  DataType data_type = expression->left_data_type;

  if (expression->op.type != TOKEN_OR && expression->op.type != TOKEN_AND &&
      !(expression->op.type == TOKEN_PLUS && data_type.type == TYPE_STRING))
  {
    left = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->left_data_type),
                             vm->function->u.func);
    right = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->right_data_type),
                              vm->function->u.func);

    generate_expression(vm, left, expression->left);
    generate_expression(vm, right, expression->right);
  }

  int op = 0;

  switch (expression->op.type)
  {
  case TOKEN_PLUS:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
        data_type.type == TYPE_CHAR)
      op = MIR_ADDS;
    else if (data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_ADD;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FADD;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DADD;
    else if (data_type.type == TYPE_STRING)
    {
      ArrayExpr strings;
      array_init(&strings);

      ArrayExpr stack;
      array_init(&stack);
      array_add(&stack, expression->right);
      array_add(&stack, expression->left);

      while (array_size(&stack))
      {
        Expr* expr = array_at(&stack, stack.size - 1);
        array_del_last(&stack);

        if (expr->type == EXPR_BINARY && expr->binary.op.type == TOKEN_PLUS)
        {
          array_add(&stack, expr->binary.right);
          array_add(&stack, expr->binary.left);
        }
        else if (expr->type == EXPR_GROUP)
        {
          array_add(&stack, expr->group.expr);
        }
        else
        {
          array_add(&strings, expr);
        }
      }

      Function* string_concat = generate_string_concat_function(vm, strings.size);

      ArrayMIR_op_t arguments;
      array_init(&arguments);
      array_add(&arguments, MIR_new_ref_op(vm->ctx, string_concat->proto));
      array_add(&arguments, MIR_new_ref_op(vm->ctx, string_concat->func));
      array_add(&arguments, MIR_new_reg_op(vm->ctx, dest));

      Expr* string;
      array_foreach(&strings, string)
      {
        MIR_reg_t n = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->left_data_type),
                                        vm->function->u.func);
        generate_expression(vm, n, string);

        array_add(&arguments, MIR_new_reg_op(vm->ctx, n));
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn_arr(vm->ctx, MIR_CALL, arguments.size, arguments.elems));
      return;
    }
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }

    else
      UNREACHABLE("Unsupported binary type for +");

    break;
  case TOKEN_MINUS:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
        data_type.type == TYPE_CHAR)
      op = MIR_SUBS;
    else if (data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_SUB;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FSUB;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DSUB;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for -");

    break;
  case TOKEN_STAR:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
        data_type.type == TYPE_CHAR)
      op = MIR_MULS;
    else if (data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_MUL;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FMUL;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DMUL;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for *");

    break;
  case TOKEN_SLASH:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
      op = MIR_DIVS;
    else if (data_type.type == TYPE_UNSIGNED_INTEGER)
      op = MIR_UDIVS;
    else if (data_type.type == TYPE_LONG)
      op = MIR_DIV;
    else if (data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_UDIV;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FDIV;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DDIV;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for /");

    break;

  case TOKEN_PERCENT:
  case TOKEN_AMPERSAND:
  case TOKEN_PIPE:
  case TOKEN_CARET:
  case TOKEN_LESS_LESS:
  case TOKEN_GREATER_GREATER: {
    op = MIR_INVALID_INSN;

    switch (expression->op.type)
    {
    case TOKEN_PERCENT:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_MODS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_UMODS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_MOD;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_UMOD;

      break;
    case TOKEN_AMPERSAND:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_ANDS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_ANDS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_AND;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_AND;

      break;
    case TOKEN_PIPE:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_ORS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_ORS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_OR;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_OR;

      break;
    case TOKEN_CARET:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_XORS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_XORS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_XOR;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_XOR;

      break;
    case TOKEN_LESS_LESS:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_LSHS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_LSHS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_LSH;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_LSH;

      break;
    case TOKEN_GREATER_GREATER:
      if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_CHAR)
        op = MIR_RSHS;
      else if (data_type.type == TYPE_UNSIGNED_INTEGER)
        op = MIR_URSHS;
      else if (data_type.type == TYPE_LONG)
        op = MIR_RSH;
      else if (data_type.type == TYPE_UNSIGNED_LONG)
        op = MIR_URSH;

      break;
    default:
      UNREACHABLE("Unknown operator");
    }

    if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else if (op == MIR_INVALID_INSN)
    {
      UNREACHABLE("Unsupported binary type for %, &, |, ^, <<, >>");
    }

    break;
  }

  case TOKEN_EQUAL_EQUAL:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
        data_type.type == TYPE_BOOL || data_type.type == TYPE_CHAR)
      op = MIR_EQS;
    else if (data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_EQ;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FEQ;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DEQ;
    else if (data_type.type == TYPE_STRING)
    {
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->string_equals.proto),
                          MIR_new_ref_op(vm->ctx, vm->string_equals.func),
                          MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, left),
                          MIR_new_reg_op(vm->ctx, right)));
      return;
    }
    else if (data_type.type == TYPE_OBJECT)
    {
      if (expression->function)
        generate_binary_expression_function_call(vm, dest, expression, left, right);
      else
        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_EQ, MIR_new_reg_op(vm->ctx, dest),
                                     MIR_new_reg_op(vm->ctx, left),
                                     MIR_new_reg_op(vm->ctx, right)));
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for ==");

    break;

  case TOKEN_BANG_EQUAL:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_UNSIGNED_INTEGER ||
        data_type.type == TYPE_BOOL || data_type.type == TYPE_CHAR)
      op = MIR_NES;
    else if (data_type.type == TYPE_LONG || data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_NE;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FNE;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DNE;
    else if (data_type.type == TYPE_STRING)
    {
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, vm->string_equals.proto),
                          MIR_new_ref_op(vm->ctx, vm->string_equals.func),
                          MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, left),
                          MIR_new_reg_op(vm->ctx, right)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_EQ, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));
      return;
    }
    else if (data_type.type == TYPE_OBJECT)
    {
      if (expression->function)
        generate_binary_expression_function_call(vm, dest, expression, left, right);
      else
        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_NE, MIR_new_reg_op(vm->ctx, dest),
                                     MIR_new_reg_op(vm->ctx, left),
                                     MIR_new_reg_op(vm->ctx, right)));
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for !=");

    break;

  case TOKEN_LESS_EQUAL:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_BOOL ||
        data_type.type == TYPE_CHAR)
      op = MIR_LES;
    else if (data_type.type == TYPE_UNSIGNED_INTEGER)
      op = MIR_ULES;
    else if (data_type.type == TYPE_LONG)
      op = MIR_LE;
    else if (data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_ULE;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FLE;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DLE;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for <=");

    break;

  case TOKEN_GREATER_EQUAL:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_BOOL ||
        data_type.type == TYPE_CHAR)
      op = MIR_GES;
    else if (data_type.type == TYPE_UNSIGNED_INTEGER)
      op = MIR_UGES;
    else if (data_type.type == TYPE_LONG)
      op = MIR_GE;
    else if (data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_UGE;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FGE;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DGE;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for <=");

    break;

  case TOKEN_LESS:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_BOOL ||
        data_type.type == TYPE_CHAR)
      op = MIR_LTS;
    else if (data_type.type == TYPE_UNSIGNED_INTEGER)
      op = MIR_ULTS;
    else if (data_type.type == TYPE_LONG)
      op = MIR_LT;
    else if (data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_ULT;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FLT;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DLT;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for <");

    break;

  case TOKEN_GREATER:
    if (data_type.type == TYPE_INTEGER || data_type.type == TYPE_BOOL ||
        data_type.type == TYPE_CHAR)
      op = MIR_GTS;
    else if (data_type.type == TYPE_UNSIGNED_INTEGER)
      op = MIR_UGTS;
    else if (data_type.type == TYPE_LONG)
      op = MIR_GT;
    else if (data_type.type == TYPE_UNSIGNED_LONG)
      op = MIR_UGT;
    else if (data_type.type == TYPE_FLOAT)
      op = MIR_FGT;
    else if (data_type.type == TYPE_DOUBLE)
      op = MIR_DGT;
    else if (data_type.type == TYPE_OBJECT)
    {
      generate_binary_expression_function_call(vm, dest, expression, left, right);
      return;
    }
    else
      UNREACHABLE("Unsupported binary type for >");

    break;

  case TOKEN_AND:
    if (data_type.type == TYPE_BOOL)
    {
      MIR_label_t cont_label = MIR_new_label(vm->ctx);
      MIR_label_t if_false_label = MIR_new_label(vm->ctx);

      left = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->left_data_type),
                               vm->function->u.func);
      generate_expression(vm, left, expression->left);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BNES, MIR_new_label_op(vm->ctx, if_false_label),
                                   MIR_new_reg_op(vm->ctx, left), MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

      MIR_append_insn(vm->ctx, vm->function, if_false_label);

      right = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->right_data_type),
                                vm->function->u.func);
      generate_expression(vm, right, expression->right);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, right)));

      MIR_append_insn(vm->ctx, vm->function, cont_label);

      return;
    }
    else
      UNREACHABLE("Unsupported binary type for AND");

    break;

  case TOKEN_OR:
    if (data_type.type == TYPE_BOOL)
    {
      MIR_label_t cont_label = MIR_new_label(vm->ctx);
      MIR_label_t if_false_label = MIR_new_label(vm->ctx);

      left = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->left_data_type),
                               vm->function->u.func);
      generate_expression(vm, left, expression->left);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BNES, MIR_new_label_op(vm->ctx, if_false_label),
                                   MIR_new_reg_op(vm->ctx, left), MIR_new_int_op(vm->ctx, 0)));

      right = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->right_data_type),
                                vm->function->u.func);
      generate_expression(vm, right, expression->right);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, right)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

      MIR_append_insn(vm->ctx, vm->function, if_false_label);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function, cont_label);

      return;
    }
    else
      UNREACHABLE("Unsupported binary type for OR");

    break;

  default:
    UNREACHABLE("Unhandled binary operation");
  }

  MIR_append_insn(vm->ctx, vm->function,
                  generate_debug_info(vm, expression->op,
                                      MIR_new_insn(vm->ctx, op, MIR_new_reg_op(vm->ctx, dest),
                                                   MIR_new_reg_op(vm->ctx, left),
                                                   MIR_new_reg_op(vm->ctx, right))));
}

static void generate_unary_expression(CyVM* vm, MIR_reg_t dest, UnaryExpr* expression)
{
  if (expression->postfix_expr)
    generate_expression(vm, dest, expression->postfix_expr);

  MIR_reg_t expr =
    _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->data_type), vm->function->u.func);
  generate_expression(vm, expr, expression->expr);

  switch (expression->op.type)
  {
  case TOKEN_TILDE:
    if (expression->data_type.type == TYPE_INTEGER ||
        expression->data_type.type == TYPE_UNSIGNED_INTEGER)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_XORS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_int_op(vm->ctx, 0xFFFFFFFF)));
      break;
    }
    else if (expression->data_type.type == TYPE_LONG ||
             expression->data_type.type == TYPE_UNSIGNED_LONG)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_XOR, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_int_op(vm->ctx, 0xFFFFFFFFFFFFFFFF)));
      break;
    }
    else
      UNREACHABLE("Unsupported unary type for ~");

  case TOKEN_MINUS:
    if (expression->data_type.type == TYPE_INTEGER ||
        expression->data_type.type == TYPE_UNSIGNED_INTEGER)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NEGS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      break;
    }
    else if (expression->data_type.type == TYPE_LONG ||
             expression->data_type.type == TYPE_UNSIGNED_LONG)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NEG, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      break;
    }
    else if (expression->data_type.type == TYPE_FLOAT)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_FNEG, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      break;
    }
    else if (expression->data_type.type == TYPE_DOUBLE)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_DNEG, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      break;
    }
    else
      UNREACHABLE("Unsupported unary type for -");

  case TOKEN_BANG:
  case TOKEN_NOT:
    if (expression->data_type.type == TYPE_BOOL)
    {
      MIR_label_t cont_label = MIR_new_label(vm->ctx);
      MIR_label_t if_false_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BFS, MIR_new_label_op(vm->ctx, if_false_label),
                                   MIR_new_reg_op(vm->ctx, expr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

      MIR_append_insn(vm->ctx, vm->function, if_false_label);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function, cont_label);

      break;
    }
    else
      UNREACHABLE("Unsupported unary type for !");

  case TOKEN_PLUS_PLUS:
  case TOKEN_MINUS_MINUS:
    break;

  default:
    UNREACHABLE("Unhandled unary expression");
  }
}

static Function* generate_string_array_cast_function(CyVM* vm, Token token, DataType data_type)
{
  const char* name = memory_sprintf("string.array_cast.%s", data_type_to_string(data_type));

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    DataType element_data_type = array_data_type_element(data_type);
    bool multiline = element_data_type.type == TYPE_ARRAY || element_data_type.type == TYPE_OBJECT;

    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) },
      { .name = "dest", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) },
      { .name = "depth", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
      { .name = "list", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_ARRAY)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);
    vm->function = function->func;

    Function* string_concat = generate_string_concat_function(vm, 2);
    Function* string_pad = generate_string_pad_function(vm);

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t dest = MIR_reg(vm->ctx, "dest", vm->function->u.func);
    MIR_reg_t depth = MIR_reg(vm->ctx, "depth", vm->function->u.func);
    MIR_reg_t list = MIR_reg(vm->ctx, "list", vm->function->u.func);

    MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                 generate_array_data_op(vm, ptr)));

    MIR_reg_t tmp = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      if (multiline)
      {
        MIR_label_t if_false_label = MIR_new_label(vm->ctx);
        MIR_label_t continue_label = MIR_new_label(vm->ctx);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_BEQ, MIR_new_label_op(vm->ctx, if_false_label),
                                     generate_array_length_op(vm, ptr),
                                     MIR_new_int_op(vm->ctx, 0)));

        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "[\n", -1);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));

        MIR_append_insn(vm->ctx, vm->function, if_false_label);

        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "[", -1);

        MIR_append_insn(vm->ctx, vm->function, continue_label);
      }
      else
      {
        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "[", -1);
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, depth),
                                   MIR_new_reg_op(vm->ctx, depth), MIR_new_int_op(vm->ctx, 1)));
    }

    {
      MIR_reg_t expr =
        _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(element_data_type), vm->function->u.func);

      MIR_reg_t i = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 0)));

      MIR_label_t break_label = MIR_new_label(vm->ctx);
      MIR_label_t continue_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function, continue_label);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BGE, MIR_new_label_op(vm->ctx, break_label),
                                   MIR_new_reg_op(vm->ctx, i), generate_array_length_op(vm, ptr)));

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_reg_op(vm->ctx, expr),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    array_ptr, i, size_data_type(element_data_type))));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "", -1);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_pad->proto),
                                        MIR_new_ref_op(vm->ctx, string_pad->func),
                                        MIR_new_reg_op(vm->ctx, tmp), MIR_new_reg_op(vm->ctx, tmp),
                                        MIR_new_reg_op(vm->ctx, depth)));

      generate_string_cast(vm, token, tmp, expr, depth, list, element_data_type);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, i),
                                   MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 1)));

      {
        MIR_label_t if_false_label = MIR_new_label(vm->ctx);
        MIR_label_t continue_label = MIR_new_label(vm->ctx);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_BGE, MIR_new_label_op(vm->ctx, if_false_label),
                                     MIR_new_reg_op(vm->ctx, i),
                                     generate_array_length_op(vm, ptr)));

        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp),
                                           multiline ? ",\n" : ", ", -1);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                                          MIR_new_ref_op(vm->ctx, string_concat->func),
                                          MIR_new_reg_op(vm->ctx, dest),
                                          MIR_new_reg_op(vm->ctx, dest),
                                          MIR_new_reg_op(vm->ctx, tmp)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));

        MIR_append_insn(vm->ctx, vm->function, if_false_label);

        if (multiline)
        {
          generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "\n", -1);

          MIR_append_insn(
            vm->ctx, vm->function,
            MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                              MIR_new_ref_op(vm->ctx, string_concat->func),
                              MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, dest),
                              MIR_new_reg_op(vm->ctx, tmp)));
        }

        MIR_append_insn(vm->ctx, vm->function, continue_label);
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));
      MIR_append_insn(vm->ctx, vm->function, break_label);
    }

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, depth),
                                   MIR_new_reg_op(vm->ctx, depth), MIR_new_int_op(vm->ctx, -1)));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "]", -1);

      if (multiline)
      {
        MIR_append_insn(
          vm->ctx, vm->function,
          MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_pad->proto),
                            MIR_new_ref_op(vm->ctx, string_pad->func), MIR_new_reg_op(vm->ctx, tmp),
                            MIR_new_reg_op(vm->ctx, tmp), MIR_new_reg_op(vm->ctx, depth)));
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, dest)));
    }

    map_put_function(&vm->functions, name, function);

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static Function* generate_string_object_cast_function(CyVM* vm, Token token, DataType data_type)
{
  const char* name = memory_sprintf("string.object_cast.%s", data_type_to_string(data_type));

  Function* function = map_get_function(&vm->functions, name);
  if (!function)
  {
    DataType any_data_type = DATA_TYPE(TYPE_ANY);
    any_data_type.any = ALLOC(AnyStmt);
    any_data_type.any->name = TOKEN_EMPTY();
    any_data_type.any->name.lexeme = "any";

    unsigned char list_count = 1;
    DataType list_element_data_type = any_data_type;
    DataType list_data_type = DATA_TYPE(TYPE_ARRAY);
    list_data_type.array.count = &list_count;
    list_data_type.array.data_type = &list_element_data_type;

    MIR_type_t return_type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING));
    MIR_var_t params[] = {
      { .name = "ptr", .size = 0, .type = data_type_to_sized_mir_type(data_type) },
      { .name = "dest", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_STRING)) },
      { .name = "depth", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_INTEGER)) },
      { .name = "list", .size = 0, .type = data_type_to_sized_mir_type(DATA_TYPE(TYPE_ARRAY)) },
    };

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    function = ALLOC(Function);
    function->proto =
      MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", name), return_type != MIR_T_UNDEF,
                        &return_type, sizeof(params) / sizeof_ptr(params), params);
    function->func = MIR_new_func_arr(vm->ctx, name, return_type != MIR_T_UNDEF, &return_type,
                                      sizeof(params) / sizeof_ptr(params), params);

    vm->function = function->func;

    map_put_function(&vm->functions, name, function);

    ClassStmt* class = data_type.class;

    Function* string_concat = generate_string_concat_function(vm, 2);
    Function* string_concat_4 = generate_string_concat_function(vm, 4);
    Function* string_pad = generate_string_pad_function(vm);
    Function* array_push = generate_array_push_function(vm, list_data_type, list_element_data_type);

    MIR_reg_t ptr = MIR_reg(vm->ctx, "ptr", vm->function->u.func);
    MIR_reg_t dest = MIR_reg(vm->ctx, "dest", vm->function->u.func);
    MIR_reg_t depth = MIR_reg(vm->ctx, "depth", vm->function->u.func);
    MIR_reg_t list = MIR_reg(vm->ctx, "list", vm->function->u.func);

    MIR_reg_t tmp = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_reg_t tmp2 = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_reg_t tmp3 = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    {
      MIR_label_t cont_label = MIR_new_label(vm->ctx);
      MIR_label_t if_false_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BF, MIR_new_label_op(vm->ctx, if_false_label),
                                   MIR_new_reg_op(vm->ctx, ptr)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

      MIR_append_insn(vm->ctx, vm->function, if_false_label);

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "null", -1);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, dest)));

      MIR_append_insn(vm->ctx, vm->function, cont_label);
    }

    {
      MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                   generate_array_data_op(vm, list)));

      MIR_reg_t i = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 0)));

      MIR_label_t break_label = MIR_new_label(vm->ctx);
      MIR_label_t continue_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function, continue_label);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BGE, MIR_new_label_op(vm->ctx, break_label),
                                   MIR_new_reg_op(vm->ctx, i), generate_array_length_op(vm, list)));

      MIR_reg_t expr = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(list_element_data_type),
                                         vm->function->u.func);
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(list_element_data_type),
                     MIR_new_reg_op(vm->ctx, expr),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(list_element_data_type), 0,
                                    array_ptr, i, size_data_type(list_element_data_type))));

      {
        MIR_label_t cont_label = MIR_new_label(vm->ctx);
        MIR_label_t if_false_label = MIR_new_label(vm->ctx);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_BEQ, MIR_new_label_op(vm->ctx, if_false_label),
                                     MIR_new_reg_op(vm->ctx, expr), MIR_new_reg_op(vm->ctx, ptr)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

        MIR_append_insn(vm->ctx, vm->function, if_false_label);

        {
          MIR_label_t cont_label = MIR_new_label(vm->ctx);
          MIR_label_t if_false_label = MIR_new_label(vm->ctx);

          MIR_append_insn(vm->ctx, vm->function,
                          MIR_new_insn(vm->ctx, MIR_BT, MIR_new_label_op(vm->ctx, if_false_label),
                                       MIR_new_reg_op(vm->ctx, i)));

          generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), class->name.lexeme,
                                             -1);
          MIR_append_insn(
            vm->ctx, vm->function,
            MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                              MIR_new_ref_op(vm->ctx, string_concat->func),
                              MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, dest),
                              MIR_new_reg_op(vm->ctx, tmp)));
          MIR_append_insn(vm->ctx, vm->function,
                          MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

          MIR_append_insn(vm->ctx, vm->function, if_false_label);

          generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp),
                                             memory_sprintf("%s$", class->name.lexeme), -1);
          MIR_append_insn(
            vm->ctx, vm->function,
            MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                              MIR_new_ref_op(vm->ctx, string_concat->func),
                              MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, dest),
                              MIR_new_reg_op(vm->ctx, tmp)));

          MIR_append_insn(
            vm->ctx, vm->function,
            MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_int_cast.proto),
                              MIR_new_ref_op(vm->ctx, vm->string_int_cast.func),
                              MIR_new_reg_op(vm->ctx, tmp), MIR_new_reg_op(vm->ctx, i)));
          MIR_append_insn(
            vm->ctx, vm->function,
            MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                              MIR_new_ref_op(vm->ctx, string_concat->func),
                              MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, dest),
                              MIR_new_reg_op(vm->ctx, tmp)));

          MIR_append_insn(vm->ctx, vm->function, cont_label);
        }

        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), "(...)", -1);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                                          MIR_new_ref_op(vm->ctx, string_concat->func),
                                          MIR_new_reg_op(vm->ctx, dest),
                                          MIR_new_reg_op(vm->ctx, dest),
                                          MIR_new_reg_op(vm->ctx, tmp)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, dest)));

        MIR_append_insn(vm->ctx, vm->function, cont_label);
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, i),
                                   MIR_new_reg_op(vm->ctx, i), MIR_new_int_op(vm->ctx, 1)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, continue_label)));

      MIR_append_insn(vm->ctx, vm->function, break_label);
    }

    {
      MIR_label_t cont_label = MIR_new_label(vm->ctx);
      MIR_label_t if_false_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_BT, MIR_new_label_op(vm->ctx, if_false_label),
                                   generate_array_length_op(vm, list)));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), class->name.lexeme, -1);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

      MIR_append_insn(vm->ctx, vm->function, if_false_label);

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp),
                                         memory_sprintf("%s$", class->name.lexeme), -1);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_int_cast.proto),
                          MIR_new_ref_op(vm->ctx, vm->string_int_cast.func),
                          MIR_new_reg_op(vm->ctx, tmp), generate_array_length_op(vm, list)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function, cont_label);
    }

    {
      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp),
                                         class->variables.size ? "(\n" : "(", -1);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, depth),
                                   MIR_new_reg_op(vm->ctx, depth), MIR_new_int_op(vm->ctx, 1)));
    }

    if (data_type.type == TYPE_OBJECT)
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, array_push->proto),
                                        MIR_new_ref_op(vm->ctx, array_push->func),
                                        MIR_new_reg_op(vm->ctx, list),
                                        MIR_new_reg_op(vm->ctx, ptr)));

    VarStmt* variable;
    array_foreach(&class->variables, variable)
    {
      MIR_reg_t expr = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(variable->data_type),
                                         vm->function->u.func);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(variable->data_type),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   generate_object_field_op(vm, variable, ptr)));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp),
                                         memory_sprintf("%s = ", variable->name.lexeme), -1);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_pad->proto),
                                        MIR_new_ref_op(vm->ctx, string_pad->func),
                                        MIR_new_reg_op(vm->ctx, tmp), MIR_new_reg_op(vm->ctx, tmp),
                                        MIR_new_reg_op(vm->ctx, depth)));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp2), "", -1);
      generate_string_cast(vm, token, tmp2, expr, depth, list, variable->data_type);

      if (_i + 1 == class->variables.size)
        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp3),
                                           memory_sprintf("\n", variable->name.lexeme), -1);
      else
        generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp3),
                                           memory_sprintf(",\n", variable->name.lexeme), -1);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(vm->ctx, 7, MIR_new_ref_op(vm->ctx, string_concat_4->proto),
                                        MIR_new_ref_op(vm->ctx, string_concat_4->func),
                                        MIR_new_reg_op(vm->ctx, dest),
                                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp),
                                        MIR_new_reg_op(vm->ctx, tmp2),
                                        MIR_new_reg_op(vm->ctx, tmp3)));
    }

    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, depth),
                                   MIR_new_reg_op(vm->ctx, depth), MIR_new_int_op(vm->ctx, -1)));

      generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, tmp), ")", -1);

      if (class->variables.size)
        MIR_append_insn(
          vm->ctx, vm->function,
          MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_pad->proto),
                            MIR_new_ref_op(vm->ctx, string_pad->func), MIR_new_reg_op(vm->ctx, tmp),
                            MIR_new_reg_op(vm->ctx, tmp), MIR_new_reg_op(vm->ctx, depth)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, dest)));
    }

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  }

  return function;
}

static void generate_string_cast(CyVM* vm, Token token, MIR_reg_t dest, MIR_reg_t expr,
                                 MIR_reg_t depth, MIR_reg_t list, DataType data_type)
{
  vm->function->u.func->leaf_p = false;

  switch (data_type.type)
  {
  case TYPE_BOOL:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_bool_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_bool_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_CHAR:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_char_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_char_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_FLOAT:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_float_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_float_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_INTEGER:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_int_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_int_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_UNSIGNED_INTEGER:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_uint_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_uint_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_LONG:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_long_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_long_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_UNSIGNED_LONG:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_ulong_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_ulong_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_DOUBLE:
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, vm->string_double_cast.proto),
                        MIR_new_ref_op(vm->ctx, vm->string_double_cast.func),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_STRING:
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  case TYPE_ARRAY: {
    Function* function = generate_string_array_cast_function(vm, token, data_type);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_call_insn(vm->ctx, 7, MIR_new_ref_op(vm->ctx, function->proto),
                                      MIR_new_ref_op(vm->ctx, function->func),
                                      MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr),
                                      MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, depth),
                                      MIR_new_reg_op(vm->ctx, list)));
    return;
  }
  case TYPE_OBJECT: {
    FuncStmt* function = get_function_member(data_type, "__str__");
    if (function)
    {
      Function* string_concat = generate_string_concat_function(vm, 2);
      MIR_reg_t tmp = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(
        vm->ctx, vm->function,
        generate_debug_info(vm, token,
                            MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, function->proto),
                                              MIR_new_ref_op(vm->ctx, function->item),
                                              MIR_new_reg_op(vm->ctx, tmp),
                                              MIR_new_reg_op(vm->ctx, expr))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_call_insn(
                        vm->ctx, 5, MIR_new_ref_op(vm->ctx, string_concat->proto),
                        MIR_new_ref_op(vm->ctx, string_concat->func), MIR_new_reg_op(vm->ctx, dest),
                        MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, tmp)));
      return;
    }
    else
    {
      Function* function = generate_string_object_cast_function(vm, token, data_type);
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_call_insn(vm->ctx, 7, MIR_new_ref_op(vm->ctx, function->proto),
                          MIR_new_ref_op(vm->ctx, function->func), MIR_new_reg_op(vm->ctx, dest),
                          MIR_new_reg_op(vm->ctx, expr), MIR_new_reg_op(vm->ctx, dest),
                          MIR_new_reg_op(vm->ctx, depth), MIR_new_reg_op(vm->ctx, list)));
      return;
    }
  }

  case TYPE_ANY:
  case TYPE_FUNCTION_POINTER: {
    MIR_label_t cont_label = MIR_new_label(vm->ctx);
    MIR_label_t if_false_label = MIR_new_label(vm->ctx);

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_BF, MIR_new_label_op(vm->ctx, if_false_label),
                                 MIR_new_reg_op(vm->ctx, expr)));

    const char* name = data_type_to_string(data_type);
    generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, dest), name, -1);

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));
    MIR_append_insn(vm->ctx, vm->function, if_false_label);

    generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, dest), "null", -1);

    MIR_append_insn(vm->ctx, vm->function, cont_label);
    return;
  }

  default: {
    const char* name = data_type_to_string(data_type);
    generate_string_literal_expression(vm, MIR_new_reg_op(vm->ctx, dest), name, -1);
    return;
  }
  }
}

static void generate_any_to_type_cast(CyVM* vm, MIR_reg_t dest, MIR_reg_t expr, AnyStmt* any,
                                      DataType to_data_type, Token to_token)
{
  MIR_label_t ok_label = MIR_new_label(vm->ctx);

  MIR_reg_t id = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_URSH, MIR_new_reg_op(vm->ctx, id),
                               MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 48)));

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BEQ, MIR_new_label_op(vm->ctx, ok_label),
                               MIR_new_reg_op(vm->ctx, id),
                               MIR_new_int_op(vm->ctx, any_type_id(any, to_data_type))));

  generate_panic(vm, "Invalid type cast.", to_token);

  MIR_append_insn(vm->ctx, vm->function, ok_label);
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_AND, MIR_new_reg_op(vm->ctx, expr),
                               MIR_new_reg_op(vm->ctx, expr),
                               MIR_new_int_op(vm->ctx, 0xFFFFFFFFFFFFUL)));

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, to_data_type.type == TYPE_FLOAT ? MIR_BITCAST_I2F : MIR_MOV,
                               MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
}

static void generate_type_to_any_cast(CyVM* vm, MIR_reg_t dest, MIR_reg_t expr, AnyStmt* any,
                                      DataType from_data_type)
{
  if (from_data_type.type == TYPE_FLOAT)
  {
    MIR_reg_t bits = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_BITCAST_F2I, MIR_new_reg_op(vm->ctx, bits),
                                 MIR_new_reg_op(vm->ctx, expr)));

    expr = bits;
  }

  uint64_t id = any_type_id(any, from_data_type) << 48;

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_AND, MIR_new_reg_op(vm->ctx, expr),
                               MIR_new_reg_op(vm->ctx, expr),
                               MIR_new_int_op(vm->ctx, 0xFFFFFFFFFFFFUL)));

  if (data_type_is_pointer(from_data_type))
  {
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_insn(vm->ctx, MIR_NEG, MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_RSH, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 63)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_AND, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, id)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_OR, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
  }
  else
  {
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_OR, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, id)));
  }
}

static void generate_cast_expression(CyVM* vm, MIR_reg_t dest, CastExpr* expression)
{
  MIR_type_t type = data_type_to_mir_type(expression->from_data_type);
  MIR_reg_t expr = 0;

  if (type != MIR_T_UNDEF)
  {
    expr = _MIR_new_temp_reg(vm->ctx, type, vm->function->u.func);

    if (expression->from_data_type.type == TYPE_FUNCTION ||
        expression->from_data_type.type == TYPE_FUNCTION_MEMBER ||
        expression->from_data_type.type == TYPE_FUNCTION_INTERNAL)
    {
      generate_function_pointer(vm, expr, expression->from_data_type);
    }
    else
    {
      generate_expression(vm, expr, expression->expr);
    }
  }

  if (expression->to_data_type.type == TYPE_STRING)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_BOOL:
    case TYPE_FLOAT:
    case TYPE_DOUBLE:
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
    case TYPE_CHAR:
    case TYPE_ARRAY:
    case TYPE_OBJECT:
    case TYPE_ALIAS:
    case TYPE_FUNCTION:
    case TYPE_FUNCTION_MEMBER:
    case TYPE_FUNCTION_INTERNAL:
    case TYPE_FUNCTION_POINTER:
    case TYPE_FUNCTION_TEMPLATE:
    case TYPE_FUNCTION_GROUP:
    case TYPE_PROTOTYPE:
    case TYPE_PROTOTYPE_TEMPLATE: {
      MIR_reg_t depth = 0;
      MIR_reg_t list = 0;

      if (expression->from_data_type.type == TYPE_OBJECT ||
          expression->from_data_type.type == TYPE_ARRAY)
      {
        depth = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->from_data_type),
                                  vm->function->u.func);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, depth),
                                     MIR_new_int_op(vm->ctx, 0)));

        list = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->from_data_type),
                                 vm->function->u.func);

        generate_default_array_initialization(vm, list);
        generate_default_initialization(vm, dest, DATA_TYPE(TYPE_STRING));
      }

      generate_string_cast(vm, expression->type.token, dest, expr, depth, list,
                           expression->from_data_type);
      return;
    }

    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_FLOAT)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_BOOL:
    case TYPE_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_I2FS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UI2FS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UI2F, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_I2F, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_DOUBLE:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2F, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_DOUBLE)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_BOOL:
    case TYPE_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_I2DS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UI2DS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UI2D, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_I2D, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_FLOAT:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2D, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_CHAR)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_ANDS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 0xFF)));
      return;
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_AND, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 0xFF)));
      return;
    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_INTEGER)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_UNSIGNED_LONG:
    case TYPE_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_EXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_CHAR:
    case TYPE_BOOL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
      return;
    case TYPE_FLOAT:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2IS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;
    case TYPE_DOUBLE:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2IS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_UNSIGNED_INTEGER)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_INTEGER:
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UEXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_CHAR:
    case TYPE_BOOL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_FLOAT:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2UIS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_DOUBLE:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2UIS, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_LONG)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_EXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UEXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_LONG:
    case TYPE_CHAR:
    case TYPE_BOOL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_FLOAT:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_DOUBLE:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_UNSIGNED_LONG)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_EXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_UEXT32, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_LONG:
    case TYPE_CHAR:
    case TYPE_BOOL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
      return;

    case TYPE_FLOAT: {
      MIR_label_t large_label = MIR_new_label(vm->ctx);
      MIR_label_t done_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_FBGE, MIR_new_label_op(vm->ctx, large_label),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_float_op(vm->ctx, 9223372036854775808.0f)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, done_label)));

      MIR_append_insn(vm->ctx, vm->function, large_label);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_FSUB, MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_float_op(vm->ctx, 9223372036854775808.0f)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_F2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_OR, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_uint_op(vm->ctx, 1ULL << 63)));

      MIR_append_insn(vm->ctx, vm->function, done_label);
      return;
    }

    case TYPE_DOUBLE: {
      MIR_label_t large_label = MIR_new_label(vm->ctx);
      MIR_label_t done_label = MIR_new_label(vm->ctx);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_DBGE, MIR_new_label_op(vm->ctx, large_label),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_double_op(vm->ctx, 9223372036854775808.0)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, done_label)));

      MIR_append_insn(vm->ctx, vm->function, large_label);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_DSUB, MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_reg_op(vm->ctx, expr),
                                   MIR_new_double_op(vm->ctx, 9223372036854775808.0)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_D2I, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_OR, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_uint_op(vm->ctx, 1ULL << 63)));

      MIR_append_insn(vm->ctx, vm->function, done_label);
      return;
    }

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_BOOL)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_FLOAT:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_FNE, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_float_op(vm->ctx, 0.0f)));

      return;
    case TYPE_DOUBLE:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_DNE, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_double_op(vm->ctx, 0.0)));

      return;
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NES, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 0)));
      return;
    case TYPE_LONG:
    case TYPE_UNSIGNED_LONG:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NE, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 0)));
      return;
    case TYPE_STRING:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NES, MIR_new_reg_op(vm->ctx, dest),
                                   generate_string_length_op(vm, expr),
                                   MIR_new_int_op(vm->ctx, 0)));
      return;
    case TYPE_ARRAY:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NES, MIR_new_reg_op(vm->ctx, dest),
                                   generate_array_length_op(vm, expr), MIR_new_int_op(vm->ctx, 0)));
      return;
    case TYPE_ANY:
    case TYPE_NULL:
    case TYPE_OBJECT:
    case TYPE_FUNCTION_POINTER:
      if (!expression->implicit && expression->from_data_type.type == TYPE_ANY)
      {
        generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                  expression->to_data_type, expression->type.token);
        return;
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_NE, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 0)));
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_ANY)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_BOOL:
    case TYPE_CHAR:
    case TYPE_INTEGER:
    case TYPE_UNSIGNED_INTEGER:
    case TYPE_FLOAT:
    case TYPE_STRING:
    case TYPE_ARRAY:
    case TYPE_OBJECT:
    case TYPE_FUNCTION:
    case TYPE_FUNCTION_MEMBER:
    case TYPE_FUNCTION_INTERNAL:
    case TYPE_FUNCTION_POINTER:
      generate_type_to_any_cast(vm, dest, expr, expression->to_data_type.any,
                                expression->from_data_type);
      return;

    case TYPE_NULL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_ARRAY)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_OBJECT)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    case TYPE_NULL:
      generate_default_initialization(vm, dest, expression->to_data_type);
      return;
    default:
      break;
    }
  }
  else if (expression->to_data_type.type == TYPE_FUNCTION_POINTER)
  {
    switch (expression->from_data_type.type)
    {
    case TYPE_FUNCTION:
    case TYPE_FUNCTION_MEMBER:
    case TYPE_FUNCTION_INTERNAL:
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, dest),
                                   MIR_new_reg_op(vm->ctx, expr)));
      return;
    case TYPE_NULL:
      generate_default_initialization(vm, dest, expression->to_data_type);
      return;
    case TYPE_ANY:
      generate_any_to_type_cast(vm, dest, expr, expression->from_data_type.any,
                                expression->to_data_type, expression->type.token);
      return;

    default:
      break;
    }
  }

  if (equal_data_type(expression->from_data_type, expression->to_data_type))
  {
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->to_data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, expr)));
    return;
  }

  UNREACHABLE("Unsupported cast type");
}

static void generate_variable_expression(CyVM* vm, MIR_reg_t dest, VarExpr* expression)
{
  MIR_type_t type = data_type_to_mir_type(expression->data_type);
  if (type == MIR_T_UNDEF)
    return;

  if (expression->data_type.type == TYPE_FUNCTION ||
      expression->data_type.type == TYPE_FUNCTION_MEMBER ||
      expression->data_type.type == TYPE_FUNCTION_INTERNAL)
  {
    generate_function_pointer(vm, dest, expression->data_type);
    return;
  }

  Scope scope = expression->variable->scope;
  switch (scope)
  {
  case SCOPE_LOCAL:
  case SCOPE_THIS: {
    MIR_reg_t reg = scope == SCOPE_THIS ? MIR_reg(vm->ctx, "this.0", vm->function->u.func)
                                        : expression->variable->reg;

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, reg)));

    return;
  }

  case SCOPE_GLOBAL: {
    MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, ptr),
                                 MIR_new_ref_op(vm->ctx, expression->variable->item)));
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                 MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_mem_op(vm->ctx, type, 0, ptr, 0, 1)));

    return;
  }

  case SCOPE_CLASS: {
    MIR_reg_t ptr = MIR_reg(vm->ctx, "this.0", vm->function->u.func);
    MIR_append_insn(
      vm->ctx, vm->function,
      generate_debug_info(vm, expression->name,
                          MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                       MIR_new_reg_op(vm->ctx, dest),
                                       generate_object_field_op(vm, expression->variable, ptr))));

    return;
  }

  case SCOPE_NONE:
    break;
  }

  UNREACHABLE("Unhandled scope type");
}

static void generate_assignment_expression(CyVM* vm, MIR_reg_t dest, AssignExpr* expression)
{
  MIR_reg_t value = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->value_data_type),
                                      vm->function->u.func);
  generate_expression(vm, value, expression->value);

  VarStmt* variable = expression->variable;
  if (variable)
  {
    switch (variable->scope)
    {
    case SCOPE_LOCAL:
    case SCOPE_THIS: {
      MIR_reg_t reg = variable->scope == SCOPE_THIS
                        ? MIR_reg(vm->ctx, "this.0", vm->function->u.func)
                        : variable->reg;

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, reg), MIR_new_reg_op(vm->ctx, value)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, value)));

      return;
    }

    case SCOPE_GLOBAL: {
      MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, ptr),
                                   MIR_new_ref_op(vm->ctx, expression->variable->item)));
      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(
          vm->ctx, data_type_to_mov_type(expression->data_type),
          MIR_new_mem_op(vm->ctx, data_type_to_mir_type(expression->data_type), 0, ptr, 0, 1),
          MIR_new_reg_op(vm->ctx, value)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, value)));

      return;
    }

    case SCOPE_CLASS: {
      MIR_reg_t ptr;

      if (expression->target->type == EXPR_ACCESS)
      {
        ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
        generate_expression(vm, ptr, expression->target->access.expr);
      }
      else
      {
        ptr = MIR_reg(vm->ctx, "this.0", vm->function->u.func);
      }

      MIR_append_insn(
        vm->ctx, vm->function,
        generate_debug_info(vm, expression->op,
                            MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                         generate_object_field_op(vm, expression->variable, ptr),
                                         MIR_new_reg_op(vm->ctx, value))));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, value)));

      return;
    }

    case SCOPE_NONE:
      break;
    }

    UNREACHABLE("Unhandled scope type");
  }
  else
  {
    if (expression->target->type != EXPR_INDEX)
    {
      UNREACHABLE("Unhandled expression type");
    }

    MIR_reg_t ptr =
      _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->target->index.expr_data_type),
                        vm->function->u.func);
    generate_expression(vm, ptr, expression->target->index.expr);

    MIR_reg_t index =
      _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->target->index.index_data_type),
                        vm->function->u.func);
    generate_expression(vm, index, expression->target->index.index);

    if (expression->target->index.expr_data_type.type == TYPE_OBJECT)
    {
      if (expression->function->data_type.type == TYPE_VOID)
        MIR_append_insn(
          vm->ctx, vm->function,
          generate_debug_info(
            vm, expression->op,
            MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, expression->function->proto),
                              MIR_new_ref_op(vm->ctx, expression->function->item),
                              MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index),
                              MIR_new_reg_op(vm->ctx, value))));
      else
        MIR_append_insn(
          vm->ctx, vm->function,
          generate_debug_info(
            vm, expression->op,
            MIR_new_call_insn(vm->ctx, 6, MIR_new_ref_op(vm->ctx, expression->function->proto),
                              MIR_new_ref_op(vm->ctx, expression->function->item),
                              MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, ptr),
                              MIR_new_reg_op(vm->ctx, index), MIR_new_reg_op(vm->ctx, value))));
    }
    else
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, ptr),
                                   MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index),
                                   generate_array_length_op(vm, ptr)));

      MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

      MIR_append_insn(
        vm->ctx, vm->function,
        generate_debug_info(vm, expression->op,
                            MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                         generate_array_data_op(vm, ptr))));

      DataType element_data_type =
        array_data_type_element(expression->target->index.expr_data_type);

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    array_ptr, index, size_data_type(element_data_type)),
                     MIR_new_reg_op(vm->ctx, value)));

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                                   MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, value)));
    }
  }
}

static void generate_call_expression(CyVM* vm, MIR_reg_t dest, CallExpr* expression)
{
  MIR_item_t proto = NULL;
  MIR_item_t func = NULL;
  bool should_inline = false;

  if (expression->callee_data_type.type == TYPE_ALIAS)
  {
    if (expression->arguments.size)
      generate_expression(vm, dest, array_at(&expression->arguments, 0));
    else
      generate_default_initialization(vm, dest, *expression->callee_data_type.alias.data_type);

    return;
  }
  else if (expression->callee_data_type.type == TYPE_FUNCTION_INTERNAL)
  {
    if (generate_function_internal_intrinsic(vm, dest, expression))
      return;

    Function* internal = generate_function_internal(vm, expression->callee_data_type);
    proto = internal->proto;
    func = internal->func;
  }
  else if (expression->callee_data_type.type == TYPE_PROTOTYPE)
  {
    proto = expression->function->proto_prototype;
    func = expression->function->item_prototype;
    should_inline = true;
  }
  else if (expression->callee_data_type.type == TYPE_FUNCTION_POINTER)
  {
    proto = data_type_to_proto(vm, expression->callee_data_type);
    should_inline = true;
  }
  else
  {
    proto = expression->function->proto;
    func = expression->function->item;
  }

  assert(proto != NULL);

  ArrayMIR_op_t arguments;
  array_init(&arguments);
  array_add(&arguments, MIR_new_ref_op(vm->ctx, proto));

  if (expression->callee_data_type.type == TYPE_FUNCTION_POINTER)
  {
    MIR_reg_t callee_ptr = _MIR_new_temp_reg(
      vm->ctx, data_type_to_mir_type(expression->callee_data_type), vm->function->u.func);
    generate_expression(vm, callee_ptr, expression->callee);

    MIR_reg_t temp = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_SUB, MIR_new_reg_op(vm->ctx, temp),
                                 MIR_new_reg_op(vm->ctx, callee_ptr),
                                 MIR_new_ref_op(vm->ctx, vm->thunk_addr)));

    MIR_reg_t offset = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, offset), MIR_new_int_op(vm->ctx, 16)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, offset),
                                 MIR_new_reg_op(vm->ctx, offset), MIR_new_reg_op(vm->ctx, temp),
                                 MIR_new_ref_op(vm->ctx, vm->thunk_size)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_ADD, MIR_new_reg_op(vm->ctx, callee_ptr),
                                 MIR_new_reg_op(vm->ctx, callee_ptr),
                                 MIR_new_reg_op(vm->ctx, offset)));

    array_add(&arguments, MIR_new_reg_op(vm->ctx, callee_ptr));
  }
  else
  {
    assert(func != NULL);

    array_add(&arguments, MIR_new_ref_op(vm->ctx, func));
  }

  if (expression->return_data_type.type != TYPE_VOID)
    array_add(&arguments, MIR_new_reg_op(vm->ctx, dest));

  Expr* argument;
  array_foreach(&expression->arguments, argument)
  {
    MIR_reg_t temp =
      _MIR_new_temp_reg(vm->ctx, sized_mir_type_to_mir_type(proto->u.proto->args->varr[_i].type),
                        vm->function->u.func);
    generate_expression(vm, temp, argument);

    array_add(&arguments, MIR_new_reg_op(vm->ctx, temp));
  }

  if (!should_inline)
    vm->function->u.func->leaf_p = false;

  MIR_append_insn(
    vm->ctx, vm->function,
    generate_debug_info(vm, expression->callee_token,
                        MIR_new_insn_arr(vm->ctx, should_inline ? MIR_INLINE : MIR_CALL,
                                         arguments.size, arguments.elems)));
}

static void generate_access_expression(CyVM* vm, MIR_reg_t dest, AccessExpr* expression)
{
  if (expression->data_type.type == TYPE_FUNCTION ||
      expression->data_type.type == TYPE_FUNCTION_MEMBER ||
      expression->data_type.type == TYPE_FUNCTION_INTERNAL)
  {
    generate_function_pointer(vm, dest, expression->data_type);
    return;
  }

  MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->expr_data_type),
                                    vm->function->u.func);
  generate_expression(vm, ptr, expression->expr);

  if (expression->expr_data_type.type == TYPE_STRING)
  {
    if (strcmp(expression->name.lexeme, "length") == 0)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest),
                                   generate_string_length_op(vm, ptr)));

      return;
    }

    UNREACHABLE("Unhandled string access name");
  }
  else if (expression->expr_data_type.type == TYPE_ARRAY)
  {
    if (strcmp(expression->name.lexeme, "length") == 0)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest),
                                   generate_array_length_op(vm, ptr)));
      return;
    }
    else if (strcmp(expression->name.lexeme, "capacity") == 0)
    {
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                   MIR_new_reg_op(vm->ctx, dest),
                                   generate_array_capacity_op(vm, ptr)));
      return;
    }

    UNREACHABLE("Unhandled array access name");
  }
  else
  {
    MIR_append_insn(
      vm->ctx, vm->function,
      generate_debug_info(vm, expression->name,
                          MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                       MIR_new_reg_op(vm->ctx, dest),
                                       generate_object_field_op(vm, expression->variable, ptr))));

    return;
  }
}

static void generate_index_expression(CyVM* vm, MIR_reg_t dest, IndexExpr* expression)
{
  MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->expr_data_type),
                                    vm->function->u.func);
  generate_expression(vm, ptr, expression->expr);

  MIR_reg_t index = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(expression->index_data_type),
                                      vm->function->u.func);
  generate_expression(vm, index, expression->index);

  switch (expression->expr_data_type.type)
  {
  case TYPE_STRING: {
    MIR_reg_t length = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, length),
                                 generate_string_length_op(vm, ptr)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, ptr),
                                 MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index),
                                 MIR_new_reg_op(vm->ctx, length)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, index),
                                 MIR_new_reg_op(vm->ctx, index), MIR_new_reg_op(vm->ctx, index),
                                 MIR_new_reg_op(vm->ctx, length)));

    MIR_append_insn(
      vm->ctx, vm->function,
      generate_debug_info(vm, expression->index_token,
                          MIR_new_insn(vm->ctx, data_type_to_mov_type(expression->data_type),
                                       MIR_new_reg_op(vm->ctx, dest),
                                       generate_string_at_op(vm, ptr, index))));
    return;
  }
  case TYPE_ARRAY: {
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_CCLEAR, MIR_new_reg_op(vm->ctx, ptr),
                                 MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index),
                                 generate_array_length_op(vm, ptr)));

    MIR_reg_t array_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);

    MIR_append_insn(
      vm->ctx, vm->function,
      generate_debug_info(vm, expression->index_token,
                          MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, array_ptr),
                                       generate_array_data_op(vm, ptr))));

    DataType element_data_type = array_data_type_element(expression->expr_data_type);

    MIR_append_insn(
      vm->ctx, vm->function,
      generate_debug_info(
        vm, expression->index_token,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_reg_op(vm->ctx, dest),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type), 0,
                                    array_ptr, index, size_data_type(element_data_type)))));

    return;
  }
  case TYPE_OBJECT: {
    if (expression->function->data_type.type == TYPE_VOID)
      MIR_append_insn(
        vm->ctx, vm->function,
        generate_debug_info(
          vm, expression->index_token,
          MIR_new_call_insn(vm->ctx, 4, MIR_new_ref_op(vm->ctx, expression->function->proto),
                            MIR_new_ref_op(vm->ctx, expression->function->item),
                            MIR_new_reg_op(vm->ctx, ptr), MIR_new_reg_op(vm->ctx, index))));
    else
      MIR_append_insn(
        vm->ctx, vm->function,
        generate_debug_info(
          vm, expression->index_token,
          MIR_new_call_insn(vm->ctx, 5, MIR_new_ref_op(vm->ctx, expression->function->proto),
                            MIR_new_ref_op(vm->ctx, expression->function->item),
                            MIR_new_reg_op(vm->ctx, dest), MIR_new_reg_op(vm->ctx, ptr),
                            MIR_new_reg_op(vm->ctx, index))));

    return;
  }
  default:
    UNREACHABLE("Unhandled index type");
  }
}

static void generate_array_expression(CyVM* vm, MIR_reg_t dest, LiteralArrayExpr* expression)
{
  if (expression->values.size)
  {
    MIR_reg_t data_ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    DataType element_data_type = array_data_type_element(expression->data_type);

    generate_malloc_expression(vm, dest, MIR_new_int_op(vm->ctx, sizeof(CyArray)));

    if (data_type_is_pointer(element_data_type))
      generate_malloc_expression(
        vm, data_ptr,
        MIR_new_int_op(vm->ctx, size_data_type(element_data_type) * expression->values.size));
    else
      generate_malloc_atomic_expression(
        vm, data_ptr,
        MIR_new_int_op(vm->ctx, size_data_type(element_data_type) * expression->values.size));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, generate_array_length_op(vm, dest),
                                 MIR_new_int_op(vm->ctx, expression->values.size)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, generate_array_capacity_op(vm, dest),
                                 MIR_new_int_op(vm->ctx, expression->values.size)));

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, generate_array_data_op(vm, dest),
                                 MIR_new_reg_op(vm->ctx, data_ptr)));

    MIR_reg_t item =
      _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(element_data_type), vm->function->u.func);
    Expr* value;
    array_foreach(&expression->values, value)
    {
      generate_expression(vm, item, value);

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(vm->ctx, data_type_to_mov_type(element_data_type),
                     MIR_new_mem_op(vm->ctx, data_type_to_sized_mir_type(element_data_type),
                                    _i * size_data_type(element_data_type), data_ptr, 0, 1),
                     MIR_new_reg_op(vm->ctx, item)));
    }
  }
  else
  {
    generate_default_array_initialization(vm, dest);
  }
}

static void generate_is_expression(CyVM* vm, MIR_reg_t dest, IsExpr* expression)
{
  assert(expression->expr_data_type.type == TYPE_ANY);

  generate_expression(vm, dest, expression->expr);

  if (expression->is_data_type.type == TYPE_ANY)
  {
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_NE, MIR_new_reg_op(vm->ctx, dest),
                                 MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 0)));
    return;
  }

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_URSH, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, 48)));

  uint64_t id = any_type_id(expression->expr_data_type.any, expression->is_data_type);
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_EQ, MIR_new_reg_op(vm->ctx, dest),
                               MIR_new_reg_op(vm->ctx, dest), MIR_new_int_op(vm->ctx, id)));
}

static void generate_if_expression(CyVM* vm, MIR_reg_t dest, IfExpr* expression)
{
  MIR_reg_t condition =
    _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(DATA_TYPE(TYPE_BOOL)), vm->function->u.func);
  generate_expression(vm, condition, expression->condition);

  MIR_label_t cont_label = MIR_new_label(vm->ctx);
  MIR_label_t if_false_label = MIR_new_label(vm->ctx);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BFS, MIR_new_label_op(vm->ctx, if_false_label),
                               MIR_new_reg_op(vm->ctx, condition)));

  generate_expression(vm, dest, expression->left);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

  MIR_append_insn(vm->ctx, vm->function, if_false_label);

  generate_expression(vm, dest, expression->right);

  MIR_append_insn(vm->ctx, vm->function, cont_label);
}

static void generate_expression(CyVM* vm, MIR_reg_t dest, Expr* expression)
{
  switch (expression->type)
  {
  case EXPR_LITERAL:
    generate_literal_expression(vm, dest, &expression->literal);
    return;
  case EXPR_BINARY:
    generate_binary_expression(vm, dest, &expression->binary);
    return;
  case EXPR_GROUP:
    generate_group_expression(vm, dest, &expression->group);
    return;
  case EXPR_UNARY:
    generate_unary_expression(vm, dest, &expression->unary);
    return;
  case EXPR_VAR:
    generate_variable_expression(vm, dest, &expression->var);
    return;
  case EXPR_ASSIGN:
    generate_assignment_expression(vm, dest, &expression->assign);
    return;
  case EXPR_CALL:
    generate_call_expression(vm, dest, &expression->call);
    return;
  case EXPR_CAST:
    generate_cast_expression(vm, dest, &expression->cast);
    return;
  case EXPR_ACCESS:
    generate_access_expression(vm, dest, &expression->access);
    return;
  case EXPR_INDEX:
    generate_index_expression(vm, dest, &expression->index);
    return;
  case EXPR_ARRAY:
    generate_array_expression(vm, dest, &expression->array);
    return;
  case EXPR_IF:
    generate_if_expression(vm, dest, &expression->cond);
    return;
  case EXPR_IS:
    generate_is_expression(vm, dest, &expression->is);
    return;
  }

  UNREACHABLE("Unhandled expression");
}

static void generate_expression_statement(CyVM* vm, ExprStmt* statement)
{
  MIR_reg_t temp = 0;

  MIR_type_t type = data_type_to_mir_type(statement->data_type);
  if (type != MIR_T_UNDEF)
    temp = _MIR_new_temp_reg(vm->ctx, type, vm->function->u.func);

  generate_expression(vm, temp, statement->expr);
}

static void generate_if_statement(CyVM* vm, IfStmt* statement)
{
  MIR_reg_t condition =
    _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(DATA_TYPE(TYPE_BOOL)), vm->function->u.func);
  generate_expression(vm, condition, statement->condition);

  MIR_label_t cont_label = MIR_new_label(vm->ctx);
  MIR_label_t if_false_label = MIR_new_label(vm->ctx);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BFS, MIR_new_label_op(vm->ctx, if_false_label),
                               MIR_new_reg_op(vm->ctx, condition)));

  generate_statements(vm, &statement->then_branch);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, cont_label)));

  MIR_append_insn(vm->ctx, vm->function, if_false_label);

  if (statement->else_branch.elems)
    generate_statements(vm, &statement->else_branch);

  MIR_append_insn(vm->ctx, vm->function, cont_label);
}

static void generate_while_statement(CyVM* vm, WhileStmt* statement)
{
  MIR_label_t previous_continue_label = vm->continue_label;
  MIR_label_t previous_break_label = vm->break_label;

  vm->continue_label = MIR_new_label(vm->ctx);
  vm->break_label = MIR_new_label(vm->ctx);

  MIR_label_t loop_label = MIR_new_label(vm->ctx);

  generate_statements(vm, &statement->initializer);

  MIR_append_insn(vm->ctx, vm->function, loop_label);

  MIR_reg_t condition =
    _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(DATA_TYPE(TYPE_BOOL)), vm->function->u.func);
  generate_expression(vm, condition, statement->condition);
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_BFS, MIR_new_label_op(vm->ctx, vm->break_label),
                               MIR_new_reg_op(vm->ctx, condition)));

  generate_statements(vm, &statement->body);

  MIR_append_insn(vm->ctx, vm->function, vm->continue_label);

  generate_statements(vm, &statement->incrementer);

  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, loop_label)));

  MIR_append_insn(vm->ctx, vm->function, vm->break_label);

  vm->continue_label = previous_continue_label;
  vm->break_label = previous_break_label;
}

static void generate_match_statement(CyVM* vm, MatchStmt* statement)
{
  if (statement->data_type.type == TYPE_ANY)
  {
    const MIR_label_t default_label = MIR_new_label(vm->ctx);
    const MIR_label_t finish_label = MIR_new_label(vm->ctx);

    if (statement->match_bodies.size)
    {
      uint64_t minimum_id = UINT64_MAX;
      uint64_t maximum_id = 0;

      ArrayStmt body;
      array_foreach(&statement->match_bodies, body)
      {
        DataType data_type = statement->match_types.elems[_i]->data_type;
        uint64_t id = any_type_id(statement->data_type.any, data_type);

        if (id < minimum_id)
          minimum_id = id;

        if (id > maximum_id)
          maximum_id = id;
      }

      const uint64_t count = maximum_id - minimum_id + 1;

      ArrayMIR_label_t labels;
      array_init(&labels);

      for (uint64_t i = 0; i < count; i++)
        array_add(&labels, default_label);

      array_foreach(&statement->match_bodies, body)
      {
        DataType data_type = statement->match_types.elems[_i]->data_type;
        uint64_t id = any_type_id(statement->data_type.any, data_type);

        labels.elems[id - minimum_id] = MIR_new_label(vm->ctx);
      }

      MIR_reg_t expr = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(statement->data_type),
                                         vm->function->u.func);
      generate_expression(vm, expr, statement->expression);

      {

        MIR_reg_t id = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_URSH, MIR_new_reg_op(vm->ctx, id),
                                     MIR_new_reg_op(vm->ctx, expr), MIR_new_int_op(vm->ctx, 48)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_SUB, MIR_new_reg_op(vm->ctx, id),
                                     MIR_new_reg_op(vm->ctx, id),
                                     MIR_new_int_op(vm->ctx, minimum_id)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_UBGE, MIR_new_label_op(vm->ctx, default_label),
                                     MIR_new_reg_op(vm->ctx, id), MIR_new_int_op(vm->ctx, count)));

        ArrayMIR_op_t arguments;
        array_init(&arguments);
        array_add(&arguments, MIR_new_reg_op(vm->ctx, id));

        MIR_label_t label;
        array_foreach(&labels, label)
        {
          array_add(&arguments, MIR_new_label_op(vm->ctx, label));
        }

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn_arr(vm->ctx, MIR_SWITCH, arguments.size, arguments.elems));
      }

      array_foreach(&statement->match_bodies, body)
      {
        VarStmt* variable_statement = statement->match_types.elems[_i];
        DataType data_type = variable_statement->data_type;
        uint64_t id = any_type_id(statement->data_type.any, data_type);

        MIR_append_insn(vm->ctx, vm->function, labels.elems[id - minimum_id]);
        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_AND, MIR_new_reg_op(vm->ctx, expr),
                                     MIR_new_reg_op(vm->ctx, expr),
                                     MIR_new_int_op(vm->ctx, 0xFFFFFFFFFFFFUL)));

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx,
                                     data_type.type == TYPE_FLOAT ? MIR_BITCAST_I2F : MIR_MOV,
                                     MIR_new_reg_op(vm->ctx, variable_statement->reg),
                                     MIR_new_reg_op(vm->ctx, expr)));

        generate_statements(vm, &body);

        MIR_append_insn(vm->ctx, vm->function,
                        MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, finish_label)));
      }
    }

    MIR_append_insn(vm->ctx, vm->function, default_label);

    generate_statements(vm, &statement->default_body);

    MIR_append_insn(vm->ctx, vm->function, finish_label);
  }
  else
  {
    ArrayStmt body;
    array_foreach(&statement->match_bodies, body)
    {
      VarStmt* variable_statement = statement->match_types.elems[_i];
      DataType variable_data_type = variable_statement->data_type;

      if (equal_data_type(*statement->data_type.alias.data_type, variable_data_type))
      {
        generate_statements(vm, &body);
        return;
      }
    }

    generate_statements(vm, &statement->default_body);
  }
}

static void generate_return_statement(CyVM* vm, ReturnStmt* statement)
{
  if (statement->expr)
  {
    MIR_reg_t temp = _MIR_new_temp_reg(
      vm->ctx, sized_mir_type_to_mir_type(*vm->function->u.func->res_types), vm->function->u.func);
    generate_expression(vm, temp, statement->expr);

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, temp)));
  }
  else
  {
    MIR_append_insn(vm->ctx, vm->function, MIR_new_ret_insn(vm->ctx, 0));
  }
}

static void generate_continue_statement(CyVM* vm)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, vm->continue_label)));
}

static void generate_break_statement(CyVM* vm)
{
  MIR_append_insn(vm->ctx, vm->function,
                  MIR_new_insn(vm->ctx, MIR_JMP, MIR_new_label_op(vm->ctx, vm->break_label)));
}

static void generate_variable_declaration(CyVM* vm, VarStmt* statement)
{
  if (statement->scope == SCOPE_GLOBAL)
  {
    if (statement->initializer)
    {
      MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, ptr),
                                   MIR_new_ref_op(vm->ctx, statement->item)));
      MIR_reg_t initializer = _MIR_new_temp_reg(
        vm->ctx, data_type_to_mir_type(statement->data_type), vm->function->u.func);
      generate_expression(vm, initializer, statement->initializer);

      MIR_append_insn(
        vm->ctx, vm->function,
        MIR_new_insn(
          vm->ctx, data_type_to_mov_type(statement->data_type),
          MIR_new_mem_op(vm->ctx, data_type_to_mir_type(statement->data_type), 0, ptr, 0, 1),
          MIR_new_reg_op(vm->ctx, initializer)));
    }
  }
  else if (statement->scope == SCOPE_LOCAL)
  {
    if (statement->initializer)
    {
      generate_expression(vm, statement->reg, statement->initializer);
    }
    else
    {
      generate_default_initialization(vm, statement->reg, statement->data_type);
    }
  }
  else
  {
    UNREACHABLE("Unexpected scope type");
  }
}

static void generate_function_declaration(CyVM* vm, FuncStmt* statement)
{
  if (statement->imported)
    return;

  if (statement->item == NULL || statement->proto == NULL)
  {
    Function* function = map_get_function(&vm->functions, statement->name.lexeme);
    if (function)
    {
      statement->item = function->func;
      statement->proto = function->proto;
      return;
    }

    init_function_declaration(vm, statement);

    function = ALLOC(Function);
    function->proto = statement->proto;
    function->func = statement->item;
    map_put_function(&vm->functions, statement->name.lexeme, function);
  }

  MIR_item_t previous_function = vm->function;
  vm->function = statement->item;

  MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
  MIR_set_curr_func(vm->ctx, vm->function->u.func);

  VarStmt* variable;
  array_foreach(&statement->variables, variable)
  {
    variable->reg =
      MIR_new_func_reg(vm->ctx, vm->function->u.func, data_type_to_mir_type(variable->data_type),
                       memory_sprintf("%s.%d", variable->name.lexeme, variable->index));
  }

  generate_statements(vm, &statement->body);

  if (statement->data_type.type == TYPE_VOID)
    MIR_append_insn(vm->ctx, vm->function, MIR_new_ret_insn(vm->ctx, 0));

  MIR_finish_func(vm->ctx);
  MIR_set_curr_func(vm->ctx, previous_func);
  vm->function = previous_function;
}

static void generate_function_template_declaration(CyVM* vm, FuncTemplateStmt* statement)
{
  FuncStmt* function_declaration;
  array_foreach(&statement->functions, function_declaration)
  {
    generate_function_declaration(vm, function_declaration);
  }
}

static void generate_class_declaration(CyVM* vm, ClassStmt* statement)
{
  ArrayFuncStmt initializer_functions;
  array_init(&initializer_functions);

  FuncStmt* function;
  array_foreach(&statement->functions, function)
  {
    if (strcmp(function->name_raw.lexeme, "__init__") == 0)
      array_add(&initializer_functions, function);

    generate_function_declaration(vm, function);
  }

  FuncTemplateStmt* function_template;
  array_foreach(&statement->function_templates, function_template)
  {
    generate_function_template_declaration(vm, function_template);
  }

  unsigned int index = 0;

  do
  {
    FuncStmt* initializer_function =
      initializer_functions.size ? initializer_functions.elems[index] : NULL;

    MIR_item_t previous_function = vm->function;
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);

    if (initializer_function)
    {
      vm->function = initializer_function->item_prototype;
      MIR_set_curr_func(vm->ctx, vm->function->u.func);
    }
    else
    {
      vm->function = statement->default_constructor->item_prototype;
      MIR_set_curr_func(vm->ctx, vm->function->u.func);
    }

    bool contains_pointers = false;
    VarStmt* variable;
    array_foreach(&statement->variables, variable)
    {
      if (data_type_is_pointer(variable->data_type))
      {
        contains_pointers = true;
        break;
      }
    }

    MIR_reg_t ptr = MIR_reg(vm->ctx, "this.0", vm->function->u.func);

    if (contains_pointers)
      generate_malloc_expression(vm, ptr, MIR_new_int_op(vm->ctx, statement->size));
    else
      generate_malloc_atomic_expression(vm, ptr, MIR_new_int_op(vm->ctx, statement->size));

    array_foreach(&statement->variables, variable)
    {
      MIR_reg_t initializer = _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(variable->data_type),
                                                vm->function->u.func);

      generate_default_initialization(vm, initializer, variable->data_type);

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn(vm->ctx, data_type_to_mov_type(variable->data_type),
                                   generate_object_field_op(vm, variable, ptr),
                                   MIR_new_reg_op(vm->ctx, initializer)));
    }

    array_foreach(&statement->variables, variable)
    {
      if (variable->initializer)
      {
        MIR_reg_t initializer = _MIR_new_temp_reg(
          vm->ctx, data_type_to_mir_type(variable->data_type), vm->function->u.func);

        generate_expression(vm, initializer, variable->initializer);

        MIR_append_insn(
          vm->ctx, vm->function,
          generate_debug_info(vm, variable->name,
                              MIR_new_insn(vm->ctx, data_type_to_mov_type(variable->data_type),
                                           generate_object_field_op(vm, variable, ptr),
                                           MIR_new_reg_op(vm->ctx, initializer))));
      }
    }

    if (initializer_function)
    {
      ArrayMIR_op_t arguments;
      array_init(&arguments);

      array_add(&arguments, MIR_new_ref_op(vm->ctx, initializer_function->proto));
      array_add(&arguments, MIR_new_ref_op(vm->ctx, initializer_function->item));

      for (unsigned int i = 0; i < initializer_function->parameters.size; i++)
      {
        VarStmt* parameter = array_at(&initializer_function->parameters, i);
        const char* name = memory_sprintf("%s.%d", parameter->name.lexeme, parameter->index);

        MIR_reg_t var_reg = MIR_reg(vm->ctx, name, vm->function->u.func);
        array_add(&arguments, MIR_new_reg_op(vm->ctx, var_reg));
      }

      MIR_append_insn(vm->ctx, vm->function,
                      MIR_new_insn_arr(vm->ctx, MIR_INLINE, arguments.size, arguments.elems));
    }

    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_ret_insn(vm->ctx, 1, MIR_new_reg_op(vm->ctx, ptr)));

    index++;

    MIR_finish_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, previous_func);
    vm->function = previous_function;
  } while (index < initializer_functions.size);
}

static void generate_class_template_declaration(CyVM* vm, ClassTemplateStmt* statement)
{
  ClassStmt* class_declaration;
  array_foreach(&statement->classes, class_declaration)
  {
    generate_class_declaration(vm, class_declaration);
  }
}

static void generate_statement(CyVM* vm, Stmt* statement)
{
  switch (statement->type)
  {
  case STMT_EXPR:
    generate_expression_statement(vm, &statement->expr);
    return;
  case STMT_IF:
    generate_if_statement(vm, &statement->cond);
    return;
  case STMT_WHILE:
    generate_while_statement(vm, &statement->loop);
    return;
  case STMT_MATCH:
    generate_match_statement(vm, &statement->match);
    return;
  case STMT_RETURN:
    generate_return_statement(vm, &statement->ret);
    return;
  case STMT_CONTINUE:
    generate_continue_statement(vm);
    return;
  case STMT_BREAK:
    generate_break_statement(vm);
    return;
  case STMT_VARIABLE_DECL:
    generate_variable_declaration(vm, &statement->var);
    return;
  case STMT_FUNCTION_DECL:
    generate_function_declaration(vm, &statement->func);
    return;
  case STMT_CLASS_DECL:
    generate_class_declaration(vm, &statement->class);
    return;
  case STMT_CLASS_TEMPLATE_DECL:
    generate_class_template_declaration(vm, &statement->class_template);
    return;
  case STMT_FUNCTION_TEMPLATE_DECL:
    generate_function_template_declaration(vm, &statement->func_template);
    return;
  case STMT_IMPORT:
  case STMT_ALIAS:
  case STMT_ANY:
    return;
  }

  UNREACHABLE("Unhandled statement");
}

static void generate_statements(CyVM* vm, ArrayStmt* statements)
{
  Stmt* statement;
  array_foreach(statements, statement)
  {
    generate_statement(vm, statement);
  }
}

static void init_function_declaration(CyVM* vm, FuncStmt* statement)
{
  MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
  MIR_set_curr_func(vm->ctx, NULL);

  ArrayMIR_var_t vars;
  array_init(&vars);

  VarStmt* parameter;
  array_foreach(&statement->parameters, parameter)
  {
    MIR_var_t var;
    var.name = memory_sprintf("%s.%d", parameter->name.lexeme, parameter->index);
    var.type = data_type_to_sized_mir_type(parameter->data_type);

    array_add(&vars, var);
  }

  MIR_type_t res_types[] = { data_type_to_sized_mir_type(statement->data_type) };

  statement->proto =
    MIR_new_proto_arr(vm->ctx, memory_sprintf("%s.proto", statement->name.lexeme),
                      statement->data_type.type != TYPE_VOID, res_types, vars.size, vars.elems);

  if (statement->imported)
  {
    statement->item = MIR_new_import(vm->ctx, statement->name.lexeme);
    MIR_load_external(vm->ctx, statement->name.lexeme, statement->address);
  }
  else
  {
    statement->item =
      MIR_new_func_arr(vm->ctx, statement->name.lexeme, statement->data_type.type != TYPE_VOID,
                       res_types, vars.size, vars.elems);

    array_foreach(&statement->parameters, parameter)
    {
      parameter->reg = MIR_reg(vm->ctx, vars.elems[_i].name, statement->item->u.func);
    }
  }

  MIR_set_curr_func(vm->ctx, previous_func);
}

static void init_function_template_declaration(CyVM* vm, FuncTemplateStmt* statement)
{
  FuncStmt* function_declaration;
  array_foreach(&statement->functions, function_declaration)
  {
    init_function_declaration(vm, function_declaration);
  }
}

static void init_class_declaration(CyVM* vm, ClassStmt* statement)
{
  ArrayFuncStmt initializer_functions;
  array_init(&initializer_functions);

  FuncStmt* function;
  array_foreach(&statement->functions, function)
  {
    if (strcmp(function->name_raw.lexeme, "__init__") == 0)
      array_add(&initializer_functions, function);

    init_function_declaration(vm, function);
  }

  FuncTemplateStmt* function_template;
  array_foreach(&statement->function_templates, function_template)
  {
    init_function_template_declaration(vm, function_template);
  }

  unsigned int index = 0;

  do
  {
    MIR_func_t previous_func = MIR_get_curr_func(vm->ctx);
    MIR_set_curr_func(vm->ctx, NULL);

    FuncStmt* initializer_function =
      initializer_functions.size ? initializer_functions.elems[index] : NULL;

    const char* initalizer_name =
      initializer_functions.size > 0
        ? function_data_type_to_string(statement->name.lexeme,
                                       initializer_function->function_data_type, false)
        : memory_sprintf("%s()", statement->name.lexeme);

    ArrayMIR_var_t vars;
    array_init(&vars);

    if (initializer_function)
    {
      for (unsigned int i = 1; i < initializer_function->parameters.size; i++)
      {
        VarStmt* parameter = array_at(&initializer_function->parameters, i);

        MIR_var_t var;
        var.name = memory_sprintf("%s.%d", parameter->name.lexeme, parameter->index);
        var.type = data_type_to_sized_mir_type(parameter->data_type);

        array_add(&vars, var);
      }
    }

    MIR_item_t item = MIR_new_func_arr(
      vm->ctx, initalizer_name, 1,
      (MIR_type_t[]){ data_type_to_sized_mir_type(DATA_TYPE(TYPE_OBJECT)) }, vars.size, vars.elems);

    MIR_item_t proto = MIR_new_proto_arr(
      vm->ctx, memory_sprintf("%s.proto", initalizer_name), 1,
      (MIR_type_t[]){ data_type_to_sized_mir_type(DATA_TYPE(TYPE_OBJECT)) }, vars.size, vars.elems);

    MIR_new_func_reg(vm->ctx, item->u.func, data_type_to_mir_type(DATA_TYPE(TYPE_OBJECT)),
                     "this.0");

    if (initializer_function)
    {
      initializer_function->item_prototype = item;
      initializer_function->proto_prototype = proto;
    }
    else
    {
      statement->default_constructor->item_prototype = item;
      statement->default_constructor->proto_prototype = proto;
    }

    MIR_set_curr_func(vm->ctx, previous_func);
    index++;

  } while (index < initializer_functions.size);
}

static void init_class_template_declaration(CyVM* vm, ClassTemplateStmt* statement)
{
  ClassStmt* class_declaration;
  array_foreach(&statement->classes, class_declaration)
  {
    init_class_declaration(vm, class_declaration);
  }
}

static void init_variable_declaration(CyVM* vm, VarStmt* statement)
{
  if (statement->scope == SCOPE_GLOBAL)
  {
    uint64_t init = 0;
    statement->item = MIR_new_data(
      vm->ctx,
      memory_sprintf("%s.%s", statement->name.lexeme, data_type_to_string(statement->data_type)),
      data_type_to_mir_type(statement->data_type), 1, &init);
    statement->item->u.data->gc_root = data_type_is_pointer(statement->data_type);

    MIR_reg_t ptr = _MIR_new_temp_reg(vm->ctx, MIR_T_I64, vm->function->u.func);
    MIR_append_insn(vm->ctx, vm->function,
                    MIR_new_insn(vm->ctx, MIR_MOV, MIR_new_reg_op(vm->ctx, ptr),
                                 MIR_new_ref_op(vm->ctx, statement->item)));

    MIR_reg_t initializer =
      _MIR_new_temp_reg(vm->ctx, data_type_to_mir_type(statement->data_type), vm->function->u.func);
    generate_default_initialization(vm, initializer, statement->data_type);

    MIR_append_insn(
      vm->ctx, vm->function,
      MIR_new_insn(
        vm->ctx, data_type_to_mov_type(statement->data_type),
        MIR_new_mem_op(vm->ctx, data_type_to_mir_type(statement->data_type), 0, ptr, 0, 1),
        MIR_new_reg_op(vm->ctx, initializer)));
  }
  else if (statement->scope == SCOPE_LOCAL)
  {
    generate_default_initialization(vm, statement->reg, statement->data_type);
  }
  else
  {
    UNREACHABLE("Unexpected scope type");
  }
}

static void init_statement(CyVM* vm, Stmt* statement)
{
  switch (statement->type)
  {
  case STMT_VARIABLE_DECL:
    init_variable_declaration(vm, &statement->var);
    return;
  case STMT_FUNCTION_DECL:
    init_function_declaration(vm, &statement->func);
    return;
  case STMT_CLASS_DECL:
    init_class_declaration(vm, &statement->class);
    return;
  case STMT_CLASS_TEMPLATE_DECL:
    init_class_template_declaration(vm, &statement->class_template);
    return;
  case STMT_FUNCTION_TEMPLATE_DECL:
    init_function_template_declaration(vm, &statement->func_template);
    return;
  default:
    return;
  }
}

static void init_statements(CyVM* vm, ArrayStmt* statements)
{
  Stmt* statement;
  array_foreach(statements, statement)
  {
    init_statement(vm, statement);
  }
}

CyVM* cyth_init(void)
{
  CyVM* vm = malloc(sizeof(CyVM));
  vm->ctx = MIR_init();
  vm->module = MIR_new_module(vm->ctx, "main");
  vm->function = MIR_new_func(vm->ctx, "<start>", 0, 0, 0);
  vm->continue_label = NULL;
  vm->break_label = NULL;
  vm->jmp = NULL;
  vm->start = NULL;
  vm->logging = 0;
  vm->error = 0;
  vm->error_callback = error_callback;
  vm->panic_callback = panic_callback;
  vm->import_callback = import_callback;
  vm->thunk_addr = MIR_new_import(vm->ctx, "thunk_addr");
  vm->thunk_size = MIR_new_import(vm->ctx, "thunk_size");
  array_init(&vm->statements_list);

  {
    MIR_load_external(vm->ctx, "panic", (uintptr_t)panic);
    vm->panic.proto = MIR_new_proto_arr(vm->ctx, "panic.proto", 0, NULL, 4,
                                        (MIR_var_t[]){
                                          { .name = "vm", .size = 0, .type = MIR_T_I64 },
                                          { .name = "what", .size = 0, .type = MIR_T_I64 },
                                          { .name = "pc", .size = 0, .type = MIR_T_I64 },
                                          { .name = "fp", .size = 0, .type = MIR_T_I64 },
                                        });
    vm->panic.func = MIR_new_import(vm->ctx, "panic");
  }

  {
    MIR_load_external(vm->ctx, "push_jmp", (uintptr_t)push_jmp);
    vm->push_jmp.proto =
      MIR_new_proto_arr(vm->ctx, "push_jmp.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 2,
                        (MIR_var_t[]){
                          { .name = "vm", .size = 0, .type = MIR_T_I64 },
                          { .name = "new", .size = 0, .type = MIR_T_I64 },
                        });
    vm->push_jmp.func = MIR_new_import(vm->ctx, "push_jmp");
  }

  {
    MIR_load_external(vm->ctx, "pop_jmp", (uintptr_t)pop_jmp);
    vm->pop_jmp.proto = MIR_new_proto_arr(vm->ctx, "pop_jmp.proto", 0, NULL, 2,
                                          (MIR_var_t[]){
                                            { .name = "vm", .size = 0, .type = MIR_T_I64 },
                                            { .name = "old", .size = 0, .type = MIR_T_I64 },
                                          });
    vm->pop_jmp.func = MIR_new_import(vm->ctx, "pop_jmp");
  }

  {
    MIR_load_external(vm->ctx, "set_jmp", (uintptr_t)generate_setjmp());
    vm->set_jmp.proto =
      MIR_new_proto_arr(vm->ctx, "set_jmp.proto", 1, (MIR_type_t[]){ MIR_T_I32 }, 1,
                        (MIR_var_t[]){ { .name = "buf", .size = 0, .type = MIR_T_I64 } });
    vm->set_jmp.func = MIR_new_import(vm->ctx, "set_jmp");
  }

  {
    MIR_load_external(vm->ctx, "malloc", (uintptr_t)GC_malloc);
    vm->malloc.proto =
      MIR_new_proto_arr(vm->ctx, "malloc.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->malloc.func = MIR_new_import(vm->ctx, "malloc");
  }

  {
    MIR_load_external(vm->ctx, "malloc_atomic", (uintptr_t)GC_malloc_atomic);
    vm->malloc_atomic.proto =
      MIR_new_proto_arr(vm->ctx, "malloc_atomic.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->malloc_atomic.func = MIR_new_import(vm->ctx, "malloc_atomic");
  }

  {
    MIR_load_external(vm->ctx, "realloc", (uintptr_t)GC_realloc);
    vm->realloc.proto =
      MIR_new_proto_arr(vm->ctx, "realloc.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 2,
                        (MIR_var_t[]){ { .name = "ptr", .size = 0, .type = MIR_T_I64 },
                                       { .name = "size", .size = 0, .type = MIR_T_I64 } });
    vm->realloc.func = MIR_new_import(vm->ctx, "realloc");
  }

  {
    MIR_load_external(vm->ctx, "memcpy", (uintptr_t)memcpy);
    vm->memcpy.proto =
      MIR_new_proto_arr(vm->ctx, "memcpy.proto", 0, (MIR_type_t[]){ MIR_T_I64 }, 3,
                        (MIR_var_t[]){ { .name = "dest", .size = 0, .type = MIR_T_I64 },
                                       { .name = "soruce", .size = 0, .type = MIR_T_I64 },
                                       { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->memcpy.func = MIR_new_import(vm->ctx, "memcpy");
  }

  {
    MIR_load_external(vm->ctx, "memmove", (uintptr_t)memmove);
    vm->memmove.proto =
      MIR_new_proto_arr(vm->ctx, "memmove.proto", 0, (MIR_type_t[]){ MIR_T_I64 }, 3,
                        (MIR_var_t[]){ { .name = "dest", .size = 0, .type = MIR_T_I64 },
                                       { .name = "soruce", .size = 0, .type = MIR_T_I64 },
                                       { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->memmove.func = MIR_new_import(vm->ctx, "memmove");
  }

  {
    MIR_load_external(vm->ctx, "string.equals", (uintptr_t)string_equals);
    vm->string_equals.proto =
      MIR_new_proto_arr(vm->ctx, "string.equals.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 2,
                        (MIR_var_t[]){ { .name = "left", .size = 0, .type = MIR_T_I64 },
                                       { .name = "right", .size = 0, .type = MIR_T_I64 } });
    vm->string_equals.func = MIR_new_import(vm->ctx, "string.equals");
  }

  {
    MIR_load_external(vm->ctx, "string.bool_cast", (uintptr_t)string_bool_cast);
    vm->string_bool_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.bool_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->string_bool_cast.func = MIR_new_import(vm->ctx, "string.bool_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.int_cast", (uintptr_t)string_int_cast);
    vm->string_int_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.int_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I32 } });
    vm->string_int_cast.func = MIR_new_import(vm->ctx, "string.int_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.uint_cast", (uintptr_t)string_uint_cast);
    vm->string_uint_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.uint_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_U32 } });
    vm->string_uint_cast.func = MIR_new_import(vm->ctx, "string.uint_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.long_cast", (uintptr_t)string_long_cast);
    vm->string_long_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.long_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->string_long_cast.func = MIR_new_import(vm->ctx, "string.long_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.ulong_cast", (uintptr_t)string_ulong_cast);
    vm->string_ulong_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.ulong_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->string_ulong_cast.func = MIR_new_import(vm->ctx, "string.ulong_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.double_cast", (uintptr_t)string_double_cast);
    vm->string_double_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.double_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_D } });
    vm->string_double_cast.func = MIR_new_import(vm->ctx, "string.double_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.float_cast", (uintptr_t)string_float_cast);
    vm->string_float_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.float_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_F } });
    vm->string_float_cast.func = MIR_new_import(vm->ctx, "string.float_cast");
  }

  {
    MIR_load_external(vm->ctx, "string.char_cast", (uintptr_t)string_char_cast);
    vm->string_char_cast.proto =
      MIR_new_proto_arr(vm->ctx, "string.char_cast.proto", 1, (MIR_type_t[]){ MIR_T_I64 }, 1,
                        (MIR_var_t[]){ { .name = "n", .size = 0, .type = MIR_T_I64 } });
    vm->string_char_cast.func = MIR_new_import(vm->ctx, "string.char_cast");
  }

  map_init_function(&vm->functions, 0, 0);
  map_init_strbuf_mir_item(&vm->string_constants, 0, 0);
  map_init_mir_item(&vm->items, 0, 0);
  map_init_s64(&vm->typeids, 0, 0);
  map_init_sint(&vm->filenames, 0, 0);

  return vm;
}

int cyth_compile(CyVM* vm)
{
  if (vm->start)
    return false;

  checker_init(vm->statements_list, vm->error_callback, NULL);
  checker_validate();

  bool result = !checker_errors();
  if (result)
  {
    VarStmt* global_local;
    ArrayVarStmt global_local_statements = checker_global_locals();
    array_foreach(&global_local_statements, global_local)
    {
      if (global_local->index == -1)
        continue;

      global_local->scope = SCOPE_LOCAL;
      global_local->reg = MIR_new_func_reg(
        vm->ctx, vm->function->u.func, data_type_to_mir_type(global_local->data_type),
        memory_sprintf("%s.%d", global_local->name.lexeme, global_local->index));
    }

    ArrayStmt statements;
    array_foreach(&vm->statements_list, statements)
    {
      init_statements(vm, &statements);
    }

    array_foreach(&vm->statements_list, statements)
    {
      generate_statements(vm, &statements);
    }
  }

  Function start = generate_function_wrapper(vm, vm->function->u.func, false);

  MIR_append_insn(vm->ctx, vm->function, MIR_new_ret_insn(vm->ctx, 0));
  MIR_finish_func(vm->ctx);
  MIR_finish_module(vm->ctx);
  MIR_load_module(vm->ctx, vm->module);
  MIR_load_external(vm->ctx, "thunk_addr", (uintptr_t)vm->module->thunk_addr);
  MIR_load_external(vm->ctx, "thunk_size", vm->module->thunk_size);

  MIR_gen_init(vm->ctx);
  MIR_gen_set_optimize_level(vm->ctx, 3);
  MIR_link(vm->ctx, MIR_set_gen_interface, NULL);
  MIR_gen(vm->ctx, start.func);

  vm->start = (Start)(uintptr_t)start.func->u.func->machine_code;

  if (vm->logging)
    MIR_output(vm->ctx, stdout);

  GC_set_no_dls(true);

  for (MIR_item_t item = DLIST_HEAD(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_NEXT(MIR_item_t, item))
  {
    if (item->item_type != MIR_data_item)
      continue;

    if (item->u.data->el_type != MIR_T_I64)
      continue;

    if (!item->u.data->gc_root)
      continue;

    GC_add_roots(item->addr, (char*)item->addr + sizeof(uintptr_t));
  }

  MIR_gen_finish(vm->ctx);
  memory_reset();

  return result;
}

void cyth_run(CyVM* vm)
{
  if (vm->start)
    vm->start();
}

void cyth_destroy(CyVM* vm)
{
  for (MIR_item_t item = DLIST_HEAD(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_NEXT(MIR_item_t, item))
  {
    if (item->item_type != MIR_data_item)
      continue;

    if (item->u.data->el_type != MIR_T_I64)
      continue;

    if (!item->u.data->gc_root)
      continue;

    GC_remove_roots(item->addr, (char*)item->addr + sizeof(uintptr_t));
  }

  MIR_finish(vm->ctx);
  free(vm);
}

void cyth_set_error_callback(CyVM* vm, void (*error_callback)(const char* filename, int start_line,
                                                              int start_column, int end_line,
                                                              int end_column, const char* message))
{
  vm->error_callback = error_callback;
}

void cyth_set_panic_callback(CyVM* vm,
                             void (*panic_callback)(const char* filename, const char* function,
                                                    int line, int column))
{
  vm->panic_callback = panic_callback;
}

void cyth_set_import_callback(CyVM* vm, int (*import_callback)(CyVM* vm, const char* filename,
                                                               const char* importer_filename))
{
  vm->import_callback = import_callback;
}

void cyth_set_logging(CyVM* vm, int logging)
{
  vm->logging = logging;
}

int cyth_error(CyVM* vm)
{
  return vm->error;
}

int cyth_load_function(CyVM* vm, const char* signature, uintptr_t address)
{
  if (!address)
    return false;

  lexer_init(signature, signature, vm->error_callback);
  ArrayToken tokens = lexer_scan();

  if (lexer_errors())
    return false;

  parser_init(tokens, vm->error_callback);
  Stmt* statement = parser_parse_import_function_declaration_statement();

  if (parser_errors() || statement == NULL)
    return false;

  FuncStmt* function = &statement->func;
  function->address = address;

  ArrayStmt statements;
  array_init(&statements);
  array_add(&statements, statement);
  array_add(&vm->statements_list, statements);

  return true;
}

int cyth_load_string(CyVM* vm, const char* filename, const char* source)
{
  if (filename)
    filename = memory_strdup(filename);

  if (map_get_sint(&vm->filenames, filename))
    return true;

  map_put_sint(&vm->filenames, filename, true);

  lexer_init(filename, source, vm->error_callback);
  ArrayToken tokens = lexer_scan();

  if (lexer_errors())
    return false;

  parser_init(tokens, vm->error_callback);
  ArrayStmt statements = parser_parse();

  if (parser_errors())
    return false;

  Stmt* statement;
  array_foreach(&statements, statement)
  {
    switch (statement->type)
    {
    case STMT_IMPORT:
      if (!vm->import_callback)
      {
        error(vm, statement->import.keyword, "Import functionality is not enabled.");
        return false;
      }

      if (!vm->import_callback(vm, statement->import.filename.lexeme,
                               statement->import.filename.filename))
      {
        error(vm, statement->import.keyword,
              memory_sprintf("Failed to import '%s'.", statement->import.filename.lexeme));
        return false;
      }

      break;
    default:
      break;
    }
  }

  array_add(&vm->statements_list, statements);

  return true;
}

int cyth_load_file(CyVM* vm, const char* filename)
{
#ifdef _WIN32
  char path[_MAX_PATH];
  if (_fullpath(path, filename, sizeof(path)) == NULL)
    return false;
#else
  char path[PATH_MAX];
  if (realpath(filename, path) == NULL)
    return false;
#endif

  char* source = memory_read_file(path);
  if (!source)
    return false;

  return cyth_load_string(vm, path, source);
}

void* cyth_alloc(int atomic, uintptr_t size)
{
  return atomic ? GC_malloc_atomic(size) : GC_malloc(size);
}

uintptr_t cyth_get_function(CyVM* vm, const char* name)
{
  for (MIR_item_t item = DLIST_HEAD(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_NEXT(MIR_item_t, item))
  {
    if (item->item_type != MIR_func_item)
      continue;

    MIR_func_t function = item->u.func;

    if (strcmp(name, function->name) == 0)
    {
      if (function->machine_code == function->call_addr)
      {
        MIR_module_t module = MIR_new_module(vm->ctx, name);
        Function wrapper_function = generate_function_wrapper(vm, function, true);

        MIR_load_module(vm->ctx, module);
        MIR_gen_init(vm->ctx);
        MIR_gen_set_optimize_level(vm->ctx, 3);
        MIR_link(vm->ctx, MIR_set_gen_interface, NULL);
        MIR_gen(vm->ctx, wrapper_function.func);
        MIR_gen_finish(vm->ctx);
        MIR_finish_module(vm->ctx);

        function->call_addr = wrapper_function.func->u.func->machine_code;
      }

      return (uintptr_t)function->call_addr;
    }
  }

  return 0;
}

uintptr_t cyth_get_function_unsafe(CyVM* vm, const char* name)
{
  for (MIR_item_t item = DLIST_HEAD(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_NEXT(MIR_item_t, item))
  {
    if (item->item_type != MIR_func_item)
      continue;

    MIR_func_t function = item->u.func;

    if (strcmp(name, function->name) == 0)
      return (uintptr_t)function->machine_code;
  }

  return 0;
}

uintptr_t cyth_get_variable(CyVM* vm, const char* name)
{
  for (MIR_item_t item = DLIST_HEAD(MIR_item_t, vm->module->items); item != NULL;
       item = DLIST_NEXT(MIR_item_t, item))
  {
    if (item->item_type != MIR_data_item)
      continue;

    if (strcmp(name, item->u.data->name) == 0)
      return (uintptr_t)item->addr;
  }

  return 0;
}

#ifdef _WIN32
static LONG WINAPI vector_handler(EXCEPTION_POINTERS* ExceptionInfo)
{
  uintptr_t pc = 0;
  uintptr_t fp = 0;

#ifdef _M_ARM64
  pc = ExceptionInfo->ContextRecord->Pc ? ExceptionInfo->ContextRecord->Pc
                                        : ExceptionInfo->ContextRecord->Lr - 4;
  fp = ExceptionInfo->ContextRecord->Fp;
#else
  pc = ExceptionInfo->ContextRecord->Rip ? ExceptionInfo->ContextRecord->Rip
                                         : (*(uintptr_t*)ExceptionInfo->ContextRecord->Rsp) - 2;
  fp = ExceptionInfo->ContextRecord->Rbp;
#endif

  switch (ExceptionInfo->ExceptionRecord->ExceptionCode)
  {
  case EXCEPTION_INT_DIVIDE_BY_ZERO:
  case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    panic(panic_vm, "Division by zero", pc, fp);
    return EXCEPTION_CONTINUE_EXECUTION;

  case EXCEPTION_STACK_OVERFLOW:
    panic(panic_vm, "Stack overflow", pc, fp);
    return EXCEPTION_CONTINUE_EXECUTION;

  case EXCEPTION_ACCESS_VIOLATION:
    panic(panic_vm, "Invalid memory or null pointer access", pc, fp);
    return EXCEPTION_CONTINUE_EXECUTION;

  default:
    return EXCEPTION_CONTINUE_SEARCH;
  }
}
#else
static void signal_handler(int sig, siginfo_t* si, void* ctx)
{
  ucontext_t* uc = (ucontext_t*)ctx;
  uintptr_t pc = 0;
  uintptr_t fp = 0;

#if defined(__linux__) && defined(__x86_64__)
  pc = uc->uc_mcontext.gregs[REG_RIP] ? (uintptr_t)uc->uc_mcontext.gregs[REG_RIP]
                                      : (*(uintptr_t*)uc->uc_mcontext.gregs[REG_RSP]) - 2;
  fp = uc->uc_mcontext.gregs[REG_RBP];
#elif defined(__linux__) && defined(__aarch64__)
  pc = uc->uc_mcontext.pc ? uc->uc_mcontext.pc : uc->uc_mcontext.regs[30] - 4;
  fp = uc->uc_mcontext.regs[29];
#elif defined(__APPLE__) && defined(__x86_64__)
  pc = uc->uc_mcontext->__ss.__rip ? uc->uc_mcontext->__ss.__rip
                                   : (*(uintptr_t*)uc->uc_mcontext->__ss.__rsp) - 2;
  fp = uc->uc_mcontext->__ss.__rbp;
#elif defined(__APPLE__) && defined(__aarch64__)
  pc = uc->uc_mcontext->__ss.__pc ? uc->uc_mcontext->__ss.__pc : uc->uc_mcontext->__ss.__lr - 4;
  fp = uc->uc_mcontext->__ss.__fp;
#endif

  if (sig == SIGSEGV)
  {
    void* stack_base;
    size_t stack_size;

#if defined(__APPLE__)
    stack_size = pthread_get_stacksize_np(pthread_self());
    void* stack_addr = pthread_get_stackaddr_np(pthread_self());

    int stack_variable;
    if (stack_addr > (void*)&stack_variable)
      stack_base = (uint8_t*)stack_addr - stack_size;
    else
      stack_base = stack_addr;
#else
    pthread_attr_t attributes;
    pthread_getattr_np(pthread_self(), &attributes);
    pthread_attr_getstack(&attributes, &stack_base, &stack_size);
    pthread_attr_destroy(&attributes);
#endif

    uint8_t* fault = si->si_addr;

    if (fault < (uint8_t*)stack_base && fault >= (uint8_t*)stack_base - stack_size)
      panic(panic_vm, "Stack overflow", pc, fp);
    else if (fault < (uint8_t*)0xffff)
      panic(panic_vm, "Invalid memory or null pointer access", pc, fp);
    else
      panic(panic_vm, "Internal runtime error", pc, fp);
  }
  else if (sig == SIGFPE)
  {
    panic(panic_vm, "Division by zero", pc, fp);
  }
}
#endif

static CySetJMP generate_setjmp(void)
{
#ifdef _WIN32
#ifdef _M_ARM64
  static unsigned char buffer[] = {
    0x13, 0x50, 0x00, 0xa9, //      stp x19, x20, [x0,#0]
    0x15, 0x58, 0x01, 0xa9, //      stp x21, x22, [x0,#16]
    0x17, 0x60, 0x02, 0xa9, //      stp x23, x24, [x0,#32]
    0x19, 0x68, 0x03, 0xa9, //      stp x25, x26, [x0,#48]
    0x1b, 0x70, 0x04, 0xa9, //      stp x27, x28, [x0,#64]
    0x1d, 0x78, 0x05, 0xa9, //      stp x29, x30, [x0,#80]
    0xe2, 0x03, 0x00, 0x91, //      mov x2, sp
    0x02, 0x34, 0x00, 0xf9, //      str x2, [x0,#104]
    0x08, 0x24, 0x07, 0x6d, //      stp  d8,  d9, [x0,#112]
    0x0a, 0x2c, 0x08, 0x6d, //      stp d10, d11, [x0,#128]
    0x0c, 0x34, 0x09, 0x6d, //      stp d12, d13, [x0,#144]
    0x0e, 0x3c, 0x0a, 0x6d, //      stp d14, d15, [x0,#160]
    0x00, 0x00, 0x80, 0xd2, //      mov x0, #0
    0xc0, 0x03, 0x5f, 0xd6, //      ret
  };
#else
  static unsigned char buffer[] = {
    0x48, 0x89, 0x11,                                     // mov         qword ptr [rcx],rdx
    0x48, 0x89, 0x59, 0x08,                               // mov         qword ptr [rcx+8],rbx
    0x4C, 0x8D, 0x44, 0x24, 0x08,                         // lea         r8,[rsp+8]
    0x4C, 0x89, 0x41, 0x10,                               // mov         qword ptr [rcx+10h],r8
    0x48, 0x89, 0x69, 0x18,                               // mov         qword ptr [rcx+18h],rbp
    0x48, 0x89, 0x71, 0x20,                               // mov         qword ptr [rcx+20h],rsi
    0x48, 0x89, 0x79, 0x28,                               // mov         qword ptr [rcx+28h],rdi
    0x4C, 0x89, 0x61, 0x30,                               // mov         qword ptr [rcx+30h],r12
    0x4C, 0x89, 0x69, 0x38,                               // mov         qword ptr [rcx+38h],r13
    0x4C, 0x89, 0x71, 0x40,                               // mov         qword ptr [rcx+40h],r14
    0x4C, 0x89, 0x79, 0x48,                               // mov         qword ptr [rcx+48h],r15
    0x4C, 0x8B, 0x04, 0x24,                               // mov         r8,qword ptr [rsp]
    0x4C, 0x89, 0x41, 0x50,                               // mov         qword ptr [rcx+50h],r8
    0x0F, 0xAE, 0x59, 0x58,                               // stmxcsr     dword ptr [rcx+58h]
    0xD9, 0x79, 0x5C,                                     // fnstcw      word ptr [rcx+5Ch]
    0x66, 0x0F, 0x7F, 0x71, 0x60,                         // movdqa      xmmword ptr [rcx+60h],xmm6
    0x66, 0x0F, 0x7F, 0x79, 0x70,                         // movdqa      xmmword ptr [rcx+70h],xmm7
    0x66, 0x44, 0x0F, 0x7F, 0x81, 0x80, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+80h],xmm8
    0x66, 0x44, 0x0F, 0x7F, 0x89, 0x90, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+90h],xmm9
    0x66, 0x44, 0x0F, 0x7F, 0x91, 0xA0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+A0h],xmm10
    0x66, 0x44, 0x0F, 0x7F, 0x99, 0xB0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+B0h],xmm11
    0x66, 0x44, 0x0F, 0x7F, 0xA1, 0xC0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+C0h],xmm12
    0x66, 0x44, 0x0F, 0x7F, 0xA9, 0xD0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+D0h],xmm13
    0x66, 0x44, 0x0F, 0x7F, 0xB1, 0xE0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+E0h],xmm14
    0x66, 0x44, 0x0F, 0x7F, 0xB9, 0xF0, 0x00, 0x00, 0x00, // movdqa      xmmword ptr [rcx+F0h],xmm15
    0x33, 0xC0,                                           // xor         eax,eax
    0xC3,                                                 // ret
  };
#endif

  static CySetJMP setjmp = NULL;
  if (!setjmp)
  {
    setjmp = (CySetJMP)(uintptr_t)VirtualAlloc(NULL, sizeof(buffer), MEM_COMMIT, PAGE_READWRITE);
    memcpy((void*)(uintptr_t)setjmp, buffer, sizeof(buffer));

    DWORD old_protect;
    VirtualProtect((void*)(uintptr_t)setjmp, sizeof(buffer), PAGE_EXECUTE_READ, &old_protect);
  }
#endif

  return (CySetJMP)setjmp;
}

static CyLongJMP generate_longjmp(void)
{
#ifdef _WIN32
#ifdef _M_ARM64
  static unsigned char buffer[] = {
    0x13, 0x50, 0x40, 0xa9, //      ldp x19, x20, [x0,#0]
    0x15, 0x58, 0x41, 0xa9, //      ldp x21, x22, [x0,#16]
    0x17, 0x60, 0x42, 0xa9, //      ldp x23, x24, [x0,#32]
    0x19, 0x68, 0x43, 0xa9, //      ldp x25, x26, [x0,#48]
    0x1b, 0x70, 0x44, 0xa9, //      ldp x27, x28, [x0,#64]
    0x1d, 0x78, 0x45, 0xa9, //      ldp x29, x30, [x0,#80]
    0x02, 0x34, 0x40, 0xf9, //      ldr x2, [x0,#104]
    0x5f, 0x00, 0x00, 0x91, //      mov sp, x2
    0x08, 0x24, 0x47, 0x6d, //      ldp d8 , d9, [x0,#112]
    0x0a, 0x2c, 0x48, 0x6d, //      ldp d10, d11, [x0,#128]
    0x0c, 0x34, 0x49, 0x6d, //      ldp d12, d13, [x0,#144]
    0x0e, 0x3c, 0x4a, 0x6d, //      ldp d14, d15, [x0,#160]
    0xe0, 0x03, 0x01, 0xaa, //      mov x0, x1
    0x21, 0x00, 0x00, 0xb5, //      cbnz x1, ret
    0x20, 0x00, 0x80, 0xd2, // ret: mov x0, #1
    0xc0, 0x03, 0x1f, 0xd6, //      br x30
  };
#else
  static unsigned char buffer[] = {
    0x8B, 0xC2,                                           // mov         eax,edx
    0x48, 0x8B, 0x11,                                     // mov         rdx,qword ptr [rcx]
    0x48, 0x8B, 0x59, 0x08,                               // mov         rbx,qword ptr [rcx+8]
    0x48, 0x8B, 0x61, 0x10,                               // mov         rsp,qword ptr [rcx+10h]
    0x48, 0x8B, 0x69, 0x18,                               // mov         rbp,qword ptr [rcx+18h]
    0x48, 0x8B, 0x71, 0x20,                               // mov         rsi,qword ptr [rcx+20h]
    0x48, 0x8B, 0x79, 0x28,                               // mov         rdi,qword ptr [rcx+28h]
    0x4C, 0x8B, 0x61, 0x30,                               // mov         r12,qword ptr [rcx+30h]
    0x4C, 0x8B, 0x69, 0x38,                               // mov         r13,qword ptr [rcx+38h]
    0x4C, 0x8B, 0x71, 0x40,                               // mov         r14,qword ptr [rcx+40h]
    0x4C, 0x8B, 0x79, 0x48,                               // mov         r15,qword ptr [rcx+48h]
    0x4C, 0x8B, 0x41, 0x50,                               // mov         r8,qword ptr [rcx+50h]
    0x66, 0x0F, 0x6F, 0x71, 0x60,                         // movdqa      xmm6,xmmword ptr [rcx+60h]
    0x66, 0x0F, 0x6F, 0x79, 0x70,                         // movdqa      xmm7,xmmword ptr [rcx+70h]
    0x66, 0x44, 0x0F, 0x6F, 0x81, 0x80, 0x00, 0x00, 0x00, // movdqa      xmm8,xmmword ptr [rcx+80h]
    0x66, 0x44, 0x0F, 0x6F, 0x89, 0x90, 0x00, 0x00, 0x00, // movdqa      xmm9,xmmword ptr [rcx+90h]
    0x66, 0x44, 0x0F, 0x6F, 0x91, 0xA0, 0x00, 0x00, 0x00, // movdqa      xmm10,xmmword ptr [rcx+A0h]
    0x66, 0x44, 0x0F, 0x6F, 0x99, 0xB0, 0x00, 0x00, 0x00, // movdqa      xmm11,xmmword ptr [rcx+B0h]
    0x66, 0x44, 0x0F, 0x6F, 0xA1, 0xC0, 0x00, 0x00, 0x00, // movdqa      xmm12,xmmword ptr [rcx+C0h]
    0x66, 0x44, 0x0F, 0x6F, 0xA9, 0xD0, 0x00, 0x00, 0x00, // movdqa      xmm13,xmmword ptr [rcx+D0h]
    0x66, 0x44, 0x0F, 0x6F, 0xB1, 0xE0, 0x00, 0x00, 0x00, // movdqa      xmm14,xmmword ptr [rcx+E0h]
    0x66, 0x44, 0x0F, 0x6F, 0xB9, 0xF0, 0x00, 0x00, 0x00, // movdqa      xmm15,xmmword ptr [rcx+F0h]
    0x41, 0xFF, 0xE0,                                     // jmp         r8
  };
#endif

  static CyLongJMP longjmp = NULL;
  if (!longjmp)
  {
    longjmp = (CyLongJMP)(uintptr_t)VirtualAlloc(NULL, sizeof(buffer), MEM_COMMIT, PAGE_READWRITE);
    memcpy((void*)(uintptr_t)longjmp, buffer, sizeof(buffer));

    DWORD old_protect;
    VirtualProtect((void*)(uintptr_t)longjmp, sizeof(buffer), PAGE_EXECUTE_READ, &old_protect);
  }
#endif

  return (CyLongJMP)longjmp;
}

static void* push_jmp(CyVM* vm, void* new)
{
  jmp_buf* old = vm->jmp;
  vm->jmp = new;
  vm->error = 0;

  if (!old)
  {
#ifndef _WIN32
    static char stack[SIGSTKSZ * 2];
    stack_t ss = {
      .ss_size = sizeof(stack),
      .ss_sp = stack,
    };
    sigaltstack(&ss, &panic_sigstack);

    struct sigaction sa = { 0 };
    sa.sa_flags = SA_ONSTACK | SA_SIGINFO;
    sa.sa_sigaction = signal_handler;
    sigemptyset(&sa.sa_mask);

    sigaction(SIGSEGV, &sa, &panic_sigsegv);
    sigaction(SIGFPE, &sa, &panic_sigfpe);
#else
    ULONG size = 64 * 1024;
    SetThreadStackGuarantee(&size);

    panic_handler = AddVectoredExceptionHandler(1, vector_handler);
#endif

    panic_fp = (uintptr_t)new;
    panic_vm = vm;
  }

  return old;
}

static void pop_jmp(CyVM* vm, void* old)
{
  vm->jmp = old;

  if (!old)
  {
#ifdef _WIN32
    RemoveVectoredExceptionHandler(panic_handler);
    _resetstkoflw();
#else
    sigaction(SIGSEGV, &panic_sigsegv, NULL);
    sigaction(SIGFPE, &panic_sigfpe, NULL);
    sigaltstack(&panic_sigstack, NULL);
#endif

    panic_fp = 0;
    panic_vm = NULL;
  }
}
