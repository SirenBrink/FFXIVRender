# Preview crash repair, 0.4.27

The supplied crash-20261030030430.tspack shows an access violation at REST +0x322E1 while ReShadeCreateEffectRuntime initializes XIVRender's private preview runtime. Native DLSS, NR and frame generation were active before the crash. The failing stack enters from preview Finish, not from DLSS evaluation.

The original preview test released its last wrapped ReShade device/context while retaining native interfaces. That unloaded REST before the private runtimes were created. Its reported REST coverage was therefore invalid. Holding those wrapper owners alive reproduced the exact same REST exception offset.

The phase addon now observes REST's callback registrations through ReShade's exported API and guards runtime/overlay callbacks during thread-local private-preview operations. Callback addresses and signatures come from registration and SDK event traits, not hardcoded binary offsets. Original callback pointers, ownership, order and main-runtime behavior remain intact. REST's on-disk addon and configuration are unchanged. A missing or failed guard blocks private runtime creation rather than attempting an unsafe call. Native preview DLSS remains available.

The revised test holds the wrapped device and a real main swapchain alive through preview creation, rendering, preset changes, recreation and retirement. It asserts that REST stays loaded, private callbacks are skipped, and main callbacks still run. Separate guides/history, restored alpha, unchanged surrounding HUD pixels and context restoration remain covered. The pre-repair test crashes at REST +0x322E1; the repaired path passes with both the fixture and the installed RTGI preset. Installer receipts require this stronger lifetime test and the exact phase-addon hash.

The user's preview switches remain enabled. PreSR rendering and all existing shader files remain unchanged. Gameplay acceptance of the repaired preview path is still pending.
