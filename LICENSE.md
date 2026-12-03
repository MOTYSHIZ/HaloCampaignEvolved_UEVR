MIT License

Copyright (c) 2026 NitsuJack

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

---

This licence covers **this project's own** code, configuration and original art.
It does not cover, and this project does not redistribute, any Halo game asset.

The release also bundles `plugins\CutsceneDetectionPlugin.dll` (cutscene comfort), which is
**elliotttate's** work (https://github.com/elliotttate), not ours, and so is not covered by the MIT
licence above. It is a standalone UEVR plugin that UEVR loads separately -- it is not linked into
this project's code, and neither is a derivative of the other.

The settings menu's typeface, `profile\fonts\Barlow-Medium.ttf` and `Barlow-SemiBold.ttf`, is
**Barlow**, © 2017 The Barlow Project Authors (https://github.com/jpt/barlow), used under the
**SIL Open Font License 1.1**, which ships beside it as `profile\fonts\Barlow-OFL.txt`. The
platform logos in `profile\fonts\halo_vr_brand_icons.ttf` are from Simple Icons, under CC0 1.0
(see `halo_vr_brand_icons.txt` there).

The UEVR plugin SDK headers this project builds against are © praydog and are
**not** vendored here — they are fetched from https://github.com/praydog/UEVR at
build time under their own terms. See COMPILING.md.

`src\thirdparty\openvr.h` is vendored from Valve's OpenVR SDK
(https://github.com/ValveSoftware/openvr), © Valve Corporation, used under the
**BSD-3-Clause** licence reproduced below. It is used to display the cutscene hint
overlay through SteamVR; `openvr_api.dll` is never bundled — it is loaded at runtime
from the player's own SteamVR installation when present.

> Copyright (c) 2015, Valve Corporation. All rights reserved.
>
> Redistribution and use in source and binary forms, with or without modification,
> are permitted provided that the following conditions are met:
>
> 1. Redistributions of source code must retain the above copyright notice, this
>    list of conditions and the following disclaimer.
> 2. Redistributions in binary form must reproduce the above copyright notice,
>    this list of conditions and the following disclaimer in the documentation
>    and/or other materials provided with the distribution.
> 3. Neither the name of the copyright holder nor the names of its contributors
>    may be used to endorse or promote products derived from this software without
>    specific prior written permission.
>
> THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
> ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
> WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
> DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
> FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
> DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
> SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
> CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
> OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
> OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
