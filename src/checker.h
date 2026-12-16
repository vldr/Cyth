#ifndef checker_h
#define checker_h

#include "statement.h"

void expand_function_data_type(DataType data_type, DataType* return_data_type,
                               ArrayDataType* parameter_types);
bool equal_data_type(DataType left, DataType right);
bool assignable_data_type(bool permissive, DataType destination, DataType source);
int size_data_type(DataType data_type);
const char* data_type_to_string(DataType data_type);
const char* function_data_type_to_string(const char* name, DataType data_type,
                                         bool include_return_type);
DataType array_data_type_element(DataType array_data_type);

void checker_init(ArrayArrayStmt statements_list,
                  void (*error_callback)(const char* filename, int start_line, int start_column,
                                         int end_line, int end_column, const char* message),
                  void (*link_callback)(const char* ref_filename, int ref_line, int ref_column,
                                        const char* def_filename, int def_line, int def_column,
                                        int length));
void checker_init_memory_functions(void);
int checker_errors(void);
void checker_validate(void);
ArrayVarStmt checker_global_locals(void);

#endif
