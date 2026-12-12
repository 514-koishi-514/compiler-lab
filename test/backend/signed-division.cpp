/* Generate a SysY program, stdin and C++17 oracle output, then run the
   actual assembled code from the repository root:
   d=$(mktemp -d)
   c++ -std=c++17 -O2 test/backend/signed-division.cpp -o "$d/generate" &&
     (cd "$d" && ./generate) &&
     python3 test/integration/run-asm-test.py --mode elf --test-dir "$d"
   rm -r "$d"
*/
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <set>

int main() {
  std::set<int32_t> divisors{INT32_MIN};
  auto bothSigns = [&](int32_t d) {
    divisors.insert(d);
    divisors.insert(-d);
  };
  for (int d : {3, 5, 7, 10, 17, 23, 97, 127, 32003, 65521, 10000019, 998244353,
                1000000007, INT32_MAX})
    bothSigns(d);
  for (int shift = 1; shift <= 30; ++shift) {
    for (int offset = -1; offset <= 1; ++offset)
      bothSigns((1 << shift) + offset);
  }

  std::ofstream source("signed_division.sy"), input("signed_division.in"),
      output("signed_division.out");
  source << "int main() {\n  int n, x;\n";
  std::mt19937 rng(12345);
  std::uniform_int_distribution<int32_t> word(INT32_MIN, INT32_MAX);
  size_t cases = 0, bounded = 0;
  for (int32_t d : divisors) {
    // The sum of two such remainders fits in int32_t and needs at most
    // one correction, even for dividends near either signed extreme.
    const bool testSum = d >= -(1 << 30) && d <= (1 << 30);
    // Read the dividend at runtime, keeping the divisor a compile-time
    // constant. Printing both results also exercises liveness across calls.
    source << "  n = getint();\n"
              "  while (n > 0) {\n"
              "    x = getint();\n"
              "    putint(x / ("
           << d
           << ")); putch(32);\n"
              "    int r = x % ("
           << d << "); putint(r);\n";
    if (testSum)
      source << "    putch(32); putint((r + r) % (" << d << "));\n";
    source << "    putch(10);\n"
              "    n = n - 1;\n"
              "  }\n";

    std::set<int32_t> values{INT32_MIN, INT32_MIN + 1, INT32_MAX - 1,
                             INT32_MAX};
    for (int x = -512; x <= 512; ++x)
      values.insert(x);
    for (int i = 0; i < 256; ++i)
      values.insert(word(rng));
    // Include the last representable multiples near both signed extremes.
    for (int64_t k :
         std::set<int64_t>{int64_t(INT32_MIN) / d, -31, -7, -3, -2, -1, 0, 1, 2,
                           3, 7, 31, int64_t(INT32_MAX) / d}) {
      for (int delta = -2; delta <= 2; ++delta) {
        int64_t x = k * d + delta;
        if (x >= INT32_MIN && x <= INT32_MAX)
          values.insert(static_cast<int32_t>(x));
      }
    }
    if (d == -1)
      values.erase(INT32_MIN); // Both C++ operations are undefined here.
    input << values.size() << '\n';
    for (int32_t x : values) {
      input << x << '\n';
      const auto r = x % d;
      output << x / d << ' ' << r;
      if (testSum) {
        output << ' ' << (r + r) % d;
        ++bounded;
      }
      output << '\n';
    }
    cases += values.size();
  }
  source << "  return 0;\n}\n";
  output << "0\n";
  std::cout << cases << " quotient/remainder pairs across " << divisors.size()
            << " signed divisors and " << bounded << " bounded remainders\n";
  return !source || !input || !output;
}
