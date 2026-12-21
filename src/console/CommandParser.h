#pragma once

class CommandParser {
public:
  static constexpr int kMaxArgs = 12;

  // 原地按空格/制表符切分命令行；返回参数个数，超过 maxArgs 返回 -1
  static int tokenize(char* line, char** argv, int maxArgs);
};
