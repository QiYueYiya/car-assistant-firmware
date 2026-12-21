#include "CommandParser.h"

#include <stddef.h>

int CommandParser::tokenize(char* line, char** argv, int maxArgs)
{
  if (line == nullptr || argv == nullptr || maxArgs <= 0) {
    return -1;
  }
  int argc = 0;
  char* p = line;
  while (*p != '\0') {
    while (*p == ' ' || *p == '\t') {
      ++p;
    }
    if (*p == '\0') {
      break;
    }
    if (argc >= maxArgs) {
      return -1;
    }
    argv[argc++] = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
      ++p;
    }
    if (*p != '\0') {
      *p = '\0';
      ++p;
    }
  }
  return argc;
}
