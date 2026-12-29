#include "catch_amalgamated.hpp"
#include "core/queue.h"

TEST_CASE("LocalQueue growth and access") {
  SECTION("push past local storage keeps order, front and back") {
    wb::LocalQueue<int, 4> queue;
    for (int i = 0; i < 4; i++)
      REQUIRE(queue.push(i));
    REQUIRE(queue.size() == 4);
    REQUIRE(queue.front() == 0);
    REQUIRE(queue.back() == 3);

    // Pop some first so read/write offsets are non-zero when the
    // queue grows past its local storage (reserve regression:
    // offsets were recomputed after replacing the data pointer).
    REQUIRE(*queue.pop() == 0);
    REQUIRE(*queue.pop() == 1);
    for (int i = 4; i < 20; i++)
      REQUIRE(queue.push(i));

    REQUIRE(queue.size() == 18);
    REQUIRE(queue.front() == 2);
    REQUIRE(queue.back() == 19);
    for (int i = 2; i < 20; i++) {
      int* value = queue.pop();
      REQUIRE(value != nullptr);
      REQUIRE(*value == i);
    }
    REQUIRE(queue.empty());
    REQUIRE(queue.pop() == nullptr);
  }

  SECTION("explicit reserve preserves read offset") {
    wb::LocalQueue<int, 2> queue;
    queue.push(10);
    queue.push(11);
    REQUIRE(*queue.pop() == 10);
    REQUIRE(queue.reserve(64));
    REQUIRE(queue.size() == 1);
    REQUIRE(queue.front() == 11);
    REQUIRE(queue.back() == 11);
    queue.push(12);
    REQUIRE(queue.back() == 12);
    REQUIRE(*queue.pop() == 11);
    REQUIRE(*queue.pop() == 12);
    REQUIRE(queue.empty());
  }
}
