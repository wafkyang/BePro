// Darwin 27 arm64 + Apple Clang 17 only, sanitizer test executables only.
// During ASan initialization dyld copies a stack block with malloc, re-entering
// ASan before the allocator is ready. A non-capturing global block requires no
// allocation. Forward every callback and the original iterator's return code.
// The synchronous startup call runs before application threads exist.
#include <stdatomic.h>
typedef void (^Visitor)(const void *);
typedef int (*Iterator)(const unsigned char *, Visitor);
extern int dyld_shared_cache_iterate_text(const unsigned char *, Visitor);

static int visit_cache(const unsigned char *uuid, Visitor visitor) {
    static atomic_flag started = ATOMIC_FLAG_INIT;
    static Visitor startup_visitor;
    if (atomic_flag_test_and_set(&started))
        return dyld_shared_cache_iterate_text(uuid, visitor);
    startup_visitor = visitor;
    const int result = dyld_shared_cache_iterate_text(uuid, ^(const void *info) {
        startup_visitor(info);
    });
    startup_visitor = 0;
    return result;
}
__attribute__((used,section("__DATA,__interpose")))
static const struct { Iterator replacement, original; } bootstrap = {
    visit_cache, dyld_shared_cache_iterate_text
};
