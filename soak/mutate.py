import sys
root, name = sys.argv[1:]
H, P, S = (f'{root}/audio/out/{f}' for f in ('ao_avf_watch.h', 'ao_avfoundation.m', 'ao_spatial.m'))
M = {
 'carry-never': [(H, 'if (now - c->at_ns < AVF_CLOCK_CARRY_NS)', 'if (0)')],
 'carry-0': [(H, 'AVF_CLOCK_CARRY_NS      INT64_C(10000000000)', 'AVF_CLOCK_CARRY_NS      INT64_C(0)')],
 'settle-0': [(H, 'AVF_CLOCK_SETTLE_NS     INT64_C(100000000)', 'AVF_CLOCK_SETTLE_NS     INT64_C(0)')],
 'settle-300ms': [(H, 'AVF_CLOCK_SETTLE_NS     INT64_C(100000000)', 'AVF_CLOCK_SETTLE_NS     INT64_C(300000000)')],
 'settle-1s': [(H, 'AVF_CLOCK_SETTLE_NS     INT64_C(100000000)', 'AVF_CLOCK_SETTLE_NS     INT64_C(1000000000)')],
 'reopens-4': [(H, 'AVF_CLOCK_REOPENS       3', 'AVF_CLOCK_REOPENS       4')],
 'reopens-2': [(H, 'AVF_CLOCK_REOPENS       3', 'AVF_CLOCK_REOPENS       2')],
 'step-2s': [(H, 'AVF_CLOCK_STEP_NS       INT64_C(500000000)', 'AVF_CLOCK_STEP_NS       INT64_C(2000000000)')],
 'no-wait': [(H, 'w->next_at = now + wait;', 'w->next_at = now;')],
 'start-does-nothing': [(P, '        pcm_halt(p);\n    }\n    pcm_run(ao);\n    if (step == AVF_CLOCK_HAND_OVER)', '    }\n    if (step == AVF_CLOCK_HAND_OVER)'),
                        (S, '    [p->synchronizer setRate:0 time:kCMTimeInvalid];\n    [p->synchronizer setRate:1 time:kCMTimeInvalid];\n', '')],
 'loses-its-place': [(S, '    [p->synchronizer setRate:1 time:kCMTimeInvalid];\n', '    [p->synchronizer setRate:1 time:CMTimeAdd([p->synchronizer currentTime], CMTimeMake(1, 5))];\n')],
 'while-paused': [(P, '!p->pcm_started || p->pcm_paused || p->pcm_reload_requested', '!p->pcm_started || p->pcm_reload_requested'),
                  (S, 'if (!p->running || p->paused || p->reload_requested)', 'if (p->reload_requested)')],
 'asks-again': [(P, '        p->pcm_reload_requested = true;\n        ao_request_reload(ao);\n        return;\n    }\n    if (step == AVF_CLOCK_HAND_OVER) {', '        ao_request_reload(ao);\n        return;\n    }\n    if (step == AVF_CLOCK_HAND_OVER) {'),
                (S, '        p->reload_requested = true;\n        ao_request_reload(ao);\n        return;\n    }\n    // (The sink', '        ao_request_reload(ao);\n        return;\n    }\n    // (The sink')],
}
if name == 'list':
    print(*M); sys.exit()
for file, old, new in M[name]:
    t = open(file).read()
    assert t.count(old) == 1, (name, file, t.count(old))
    open(file, 'w').write(t.replace(old, new))
