# AGENTS.md — coding rules for this repository

The C style rules live in `desktop/AGENTS.md` and apply to both targets
(desktop/laptop and mobile) unchanged. Read them. The two rules repeated there
because they are broken most often:

1. **Do not break code into unnecessary helper functions.** Longer functions
   are often better. Extract only when a helper is called from two or more
   places, is needed as a callback, or is a separate transform.

2. **Few `if` blocks, few null checks.** A failure during setup is fatal where
   it happens. Check once where a value enters the program and can really be
   wrong. State invariants with `MU_ASSERT` (debug builds), not run-time `if`s.

3. **No magic numbers.** A numeric literal that encodes a decision (a speed,
   size, threshold, colour channel, timeout, capacity) gets a name. Prefer
   `static const`; keep a macro only when C requires a preprocessor token
   (array bound, case label, bit mask, stringify/concat) or when the value is
   a multi-token literal such as an RGB triple. Keep the name next to the
   thing it tunes, not in a distant "constants" dump. See
   `mu_lib/AGENTS.md` §12.13 for the full rule and examples.

When in doubt, follow `desktop/AGENTS.md` — it is the house style for `vk.c`,
`main.c`, `vk_mobile.c`, `pass_cache.c`, `platform.c` and every file in this
repo.

For mobile/Android work, start with `mobile/API_GUIDE.md`. It covers the
Android 11 / Vulkan 1.0 setup, lifecycle, `fg_mobile` passes, resources,
shaders/pipelines, input scaling, profiling and common pitfalls.
