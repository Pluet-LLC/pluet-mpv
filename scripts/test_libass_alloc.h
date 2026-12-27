// Included ahead of every file of libass by test_libass_memory.sh: its
// allocations can be made to fail (test_libass_memory.c).
#pragma once
#include <stdlib.h>
#include <string.h>
void *test_malloc(size_t size);
void *test_calloc(size_t n, size_t size);
void *test_realloc(void *p, size_t size);
char *test_strdup(const char *s);
char *test_strndup(const char *s, size_t n);
#undef strdup
#undef strndup
#define malloc(size) test_malloc(size)
#define calloc(n, size) test_calloc(n, size)
#define realloc(p, size) test_realloc(p, size)
#define strdup(s) test_strdup(s)
#define strndup(s, n) test_strndup(s, n)
