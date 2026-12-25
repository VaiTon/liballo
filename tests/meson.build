freestanding_test_cases = [
    'test_buffer',
    'test_arena',
    'test_pool',
    'test_common',
    'test_buddy',
    'test_fallback',
]

hosted_test_cases = freestanding_test_cases + [
    'test_page',
    'test_realloc',
    'test_calloc',
    'test_mtx',
    'test_c',
    'test_gen',
]

if opt_freestanding
    foreach t : freestanding_test_cases
        exe = executable(
            t + '_nostdlib',
            [t + '.c', 'nolibc_start.c'],
            dependencies: liballo,
            c_args: [
                '-DALLO_FREESTANDING',
                '-fno-stack-protector',
            ],
            link_args: ['-nostdlib', '-static'],
            override_options: ['b_sanitize=none', 'b_coverage=false'],
        )
        test(t + '_nostdlib', exe)
    endforeach
else
    foreach t : hosted_test_cases
        exe = executable(
            t,
            t + '.c',
            dependencies: liballo,
        )
        test(t, exe)
    endforeach

    afl = find_program('afl-fuzz', required: false)
    if afl.found()
        # With an AFL++ compiler, run many inputs per process (persistent mode):
        # its libFuzzer driver calls LLVMFuzzerTestOneInput directly. Other
        # compilers build a program that reads one input file.
        fuzz_args = is_afl ? ['-DFUZZING_DRIVER', '-fsanitize=fuzzer'] : []
        executable(
            'fuzz_allocator',
            'fuzz_allocator.c',
            dependencies: [liballo],
            c_args: fuzz_args,
            link_args: fuzz_args,
        )
    endif
endif
