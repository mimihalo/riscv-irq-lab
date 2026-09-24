#define main inspector_main
#include "../src/plic-inspector/plic_inspector.c"
#undef main
#include <assert.h>

int main(void)
{
    struct inspector_config cfg;
    char *args[] = {"inspector", "--board", "milkvmars"};
    assert(parse_config(3, args, &cfg) == 0);
    unsigned char *memory = calloc(1, PLIC_MMAP_SIZE);
    assert(memory);
    plic_base = memory;
    for (int i = 0; i < 4; i++) {
        assert(cfg.contexts[i] == 2 + i*2);
        assert(cfg.hart_ids[i] == i+1);
        plic_write(memory, PLIC_ENABLE_OFF(cfg.contexts[i], 0), 2);
        assert(plic_enabled(memory, cfg.contexts[i], 1));
    }
    run_inspector(&cfg); /* First frame, edit column0 to threshold7, then quit. */
    assert(atoi(screen[4]+1) == 1); /* Initial source list must not be blank. */
    assert(plic_threshold(memory, 2) == 7);
    assert(plic_threshold(memory, 1) == 0);
    assert(plic_threshold(memory, 3) == 0);
    free(memory);
    puts("PASS: actual inspector renders source1 and edits Mars S-context2 only");
}
