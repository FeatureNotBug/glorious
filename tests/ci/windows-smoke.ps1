# Native Windows end-to-end smoke test suite (`tests/ci/windows-smoke.ps1`).
# Runs on GitHub Actions `windows-latest` (or any Windows x86-64 host) using the
# Linux->Windows cross-compiled `glorious2.exe` and `libglorious_rt_win64.a`.

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$BootDir  = Join-Path $RepoRoot "build\bootstrap"
$Glorious = if ($env:GLORIOUS) { $env:GLORIOUS } else { Join-Path $BootDir "glorious2.exe" }
$GloriousBuild  = if ($env:GLORIOUS_BUILD) { $env:GLORIOUS_BUILD } else { Join-Path $BootDir "glorious-build.exe" }
$GloriousLsp    = if ($env:GLORIOUS_LSP) { $env:GLORIOUS_LSP } else { Join-Path $BootDir "glorious-lsp.exe" }
$GloriousFmt    = if ($env:GLORIOUS_FMT) { $env:GLORIOUS_FMT } else { Join-Path $BootDir "glorious-fmt.exe" }
$GloriousLint   = if ($env:GLORIOUS_LINT) { $env:GLORIOUS_LINT } else { Join-Path $BootDir "glorious-lint.exe" }
$GloriousDoc    = if ($env:GLORIOUS_DOC) { $env:GLORIOUS_DOC } else { Join-Path $BootDir "glorious-doc.exe" }
$GloriousVerify = if ($env:GLORIOUS_VERIFY) { $env:GLORIOUS_VERIFY } else { Join-Path $BootDir "glorious-verify.exe" }
$LibDir   = if ($env:GLORIOUS_LIBRARY) { $env:GLORIOUS_LIBRARY } else { Join-Path $RepoRoot "library" }
$RtPath   = if ($env:GLORIOUS_RT) { $env:GLORIOUS_RT } else { Join-Path $BootDir "libglorious_rt_win64.a" }

$env:GLORIOUS = $Glorious
$env:GLORIOUS_LIBRARY = $LibDir
$env:GLORIOUS_RT = $RtPath

$Work = Join-Path ([System.IO.Path]::GetTempPath()) ("glorious-win-smoke-" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$env:GLORIOUS_CACHE_DIR = Join-Path $Work "cache"
New-Item -ItemType Directory -Force -Path $env:GLORIOUS_CACHE_DIR | Out-Null

$script:Passed = 0
$script:Failed = 0

function Pass($msg) {
    $script:Passed++
    Write-Host "  PASS: $msg"
}

function Fail($msg) {
    $script:Failed++
    Write-Host "  FAIL: $msg" -ForegroundColor Red
}

function Run-Check($name, [scriptblock]$body) {
    try {
        & $body
    } catch {
        Fail "$name -> $($_.Exception.Message)"
    }
}

Write-Host "=== Glorious Native Windows Smoke Suite ==="
Write-Host "  Compiler : $Glorious"
Write-Host "  Runtime  : $RtPath"
Write-Host "  Library  : $LibDir"
Write-Host "  Workdir  : $Work"

if (-not (Test-Path $Glorious)) {
    Write-Host "ERROR: glorious2.exe not found at $Glorious" -ForegroundColor Red
    exit 1
}
if (-not (Test-Path $RtPath)) {
    Write-Host "ERROR: libglorious_rt_win64.a not found at $RtPath" -ForegroundColor Red
    exit 1
}
$clangVer = (& clang --version 2>&1 | Select-Object -First 1)
Write-Host "  Clang    : $clangVer"

try {
    Write-Host "`n--- [0] Stage-2 Windows toolchain binaries (--help & --version) ---"

    $toolEntries = @(
        @{ Name = "glorious2.exe";       Path = $Glorious },
        @{ Name = "glorious-build.exe";  Path = $GloriousBuild },
        @{ Name = "glorious-lsp.exe";    Path = $GloriousLsp },
        @{ Name = "glorious-fmt.exe";    Path = $GloriousFmt },
        @{ Name = "glorious-lint.exe";   Path = $GloriousLint },
        @{ Name = "glorious-doc.exe";    Path = $GloriousDoc },
        @{ Name = "glorious-verify.exe"; Path = $GloriousVerify }
    )
    foreach ($tool in $toolEntries) {
        Run-Check "$($tool.Name) --help & --version" {
            if (-not (Test-Path -LiteralPath $tool.Path)) {
                throw "missing binary at $($tool.Path)"
            }
            $helpOut = (& $tool.Path --help 2>&1 | Out-String).Trim()
            if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($helpOut)) {
                throw "--help failed (exit=$LASTEXITCODE, out='$helpOut')"
            }
            $verOut = (& $tool.Path --version 2>&1 | Out-String).Trim()
            if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($verOut)) {
                throw "--version failed (exit=$LASTEXITCODE, out='$verOut')"
            }
            Pass "$($tool.Name) launched cleanly ($verOut)"
        }
    }

    Run-Check "glorious-doc.exe --help usage check" {
        $docHelp = (& $GloriousDoc --help 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or $docHelp -notmatch "glorious-doc") {
            throw "glorious-doc.exe --help failed (exit=$LASTEXITCODE, out='$docHelp')"
        }
        Pass "glorious-doc.exe --help -> $docHelp"
    }

    Run-Check "glorious-verify.exe selftest (20/20 pure-Glorious CIC kernel checks)" {
        $stOut = (& $GloriousVerify selftest 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or $stOut -notmatch "10/10 PASSED" -or $stOut -notmatch "10/10 v2 kernel checks") {
            throw "glorious-verify.exe selftest failed (exit=$LASTEXITCODE, out='$stOut')"
        }
        Pass "glorious-verify.exe selftest -> 20/20 CIC kernel checks passed"
    }

    Write-Host "`n--- [1] Frontend & IR backends (check, core, wasm, wgsl, ptx) ---"

    Run-Check "glorious2.exe check tests/formal/coerce.glorious" {
        & $Glorious check (Join-Path $RepoRoot "tests\formal\coerce.glorious") --library $LibDir
        if ($LASTEXITCODE -ne 0) { throw "exit code $LASTEXITCODE" }
        Pass "check tests/formal/coerce.glorious"
    }

    Run-Check "glorious2.exe check tests/formal/effect_row.glorious" {
        & $Glorious check (Join-Path $RepoRoot "tests\formal\effect_row.glorious") --library $LibDir
        if ($LASTEXITCODE -ne 0) { throw "exit code $LASTEXITCODE" }
        Pass "check tests/formal/effect_row.glorious"
    }

    Run-Check "glorious2.exe core" {
        $coreOut = Join-Path $Work "coerce.core"
        & $Glorious core (Join-Path $RepoRoot "tests\formal\coerce.glorious") -o $coreOut --library $LibDir
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $coreOut) -or (Get-Item $coreOut).Length -lt 64) {
            throw "core emission failed (exit=$LASTEXITCODE)"
        }
        Pass "core IR emission ($((Get-Item $coreOut).Length) bytes)"
    }

    Run-Check "glorious2.exe wasm" {
        $wasmSrc = Join-Path $Work "pure_wasm.glorious"
        $wasmOut = Join-Path $Work "pure.wasm"
        @"
fn sum_to(n: i64) -> i64 {
    let mut s = 0;
    let mut i = 1;
    while({ i <= n }) { s = s + i; i = i + 1 };
    s
}
fn main() { let _ = sum_to(100); () }
"@ | Set-Content -Encoding UTF8 $wasmSrc
        & $Glorious wasm $wasmSrc -o $wasmOut --library $LibDir
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $wasmOut)) { throw "wasm emission failed" }
        $bytes = [System.IO.File]::ReadAllBytes($wasmOut)
        if ($bytes.Length -lt 8 -or $bytes[0] -ne 0 -or $bytes[1] -ne 0x61 -or $bytes[2] -ne 0x73 -or $bytes[3] -ne 0x6D) {
            throw "invalid wasm magic header"
        }
        Pass "wasm emission ($($bytes.Length) bytes, valid \0asm header)"
    }

    Run-Check "glorious2.exe wgsl + ptx" {
        $gpuSrc = Join-Path $Work "gpu_add.glorious"
        $wgslOut = Join-Path $Work "gpu_add.wgsl"
        $ptxOut  = Join-Path $Work "gpu_add.ptx"
        @"
use std::gpu::{global_id_x, gpu_ld_global_f32, gpu_st_global_f32, gpu_f32_add};

#[gpu_kernel]
pub fn vadd(a: u64, b: u64, out: u64, n: u32) {
    let i = global_id_x();
    if(i < n) {
        unsafe {
            let av = gpu_ld_global_f32(a, i as u64);
            let bv = gpu_ld_global_f32(b, i as u64);
            gpu_st_global_f32(out, i as u64, gpu_f32_add(av, bv))
        }
    };
}
fn main() {}
"@ | Set-Content -Encoding UTF8 $gpuSrc
        & $Glorious wgsl $gpuSrc -o $wgslOut --library $LibDir
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $wgslOut) -or (Get-Item $wgslOut).Length -lt 32) {
            throw "wgsl emission failed (exit=$LASTEXITCODE)"
        }
        & $Glorious ptx $gpuSrc -o $ptxOut --library $LibDir
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $ptxOut) -or (Get-Item $ptxOut).Length -lt 32) {
            throw "ptx emission failed (exit=$LASTEXITCODE)"
        }
        Pass "wgsl ($((Get-Item $wgslOut).Length) B) + ptx ($((Get-Item $ptxOut).Length) B) emission"
    }

    Write-Host "`n--- [2] Native Windows executable compilation & execution ---"

    # Test 1: Arithmetic, recursion, Vec, String, println
    Run-Check "native exe: hello + fib + Vec" {
        $src = Join-Path $Work "win_hello.glorious"
        $exe = Join-Path $Work "win_hello.exe"
        @"
use std::vec::{Vec};
use std::host::{run_host, println};

fn fib(n: i64) -> i64 {
    if(n <= 1) { n } else { fib(n - 1) + fib(n - 2) }
}

fn main() {
    run_host({
        let mut xs: Vec<i64> = Vec::new();
        let mut i = 1;
        while({ i <= 10 }) { Vec::push(&mut xs, fib(i)); i = i + 1 };
        let mut sum = 0;
        let mut j = 0usize;
        while({ j < xs.len() }) { sum = sum + xs[j]; j = j + 1usize };
        println((String::from("win-hello fib10=") + fib(10) + " sum=" + sum).as_str())
    })
}
"@ | Set-Content -Encoding UTF8 $src
        & $Glorious native $src -o $exe --library $LibDir --stats
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) { throw "native compile failed (exit=$LASTEXITCODE)" }
        $out = (& $exe | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "exe exited with $LASTEXITCODE" }
        if ($out -ne "win-hello fib10=55 sum=143") { throw "unexpected stdout: '$out'" }
        Pass "native exe hello+fib+Vec -> $out"
    }

    # Test 2: Fibers/resumable effects (Win64 glo3_switch + aligned fiber alloc/free!) + std::atomic + std::bits + effect-polymorphic std::task::run_inline
    Run-Check "native exe: effects, fibers, intrinsics, task::run_inline" {
        $src = Join-Path $Work "win_effects_intr.glorious"
        $exe = Join-Path $Work "win_effects_intr.exe"
        @"
use std::host::{run_host, println};
use std::atomic::{AtomicI64, Ordering};
use std::bits::{ctz_u64, clz_u64, popcnt_u64, bswap_u32};
use std::task::{run_inline, spawn, join};
use std::generator::{Yield, yield, generator, GeneratorStep, resume};

fn main() {
    run_host({
        // 1. std::atomic & std::bits (exercises archived intrinsics.c)
        let a = AtomicI64::new(10);
        let prev = AtomicI64::fetch_add(&a, 32, Ordering::SeqCst);
        let cur = AtomicI64::load(&a, Ordering::SeqCst);
        assert(prev == 10 and { cur == 42 });
        assert(ctz_u64(40u64) == 3u32);
        assert(popcnt_u64(0xF0F0u64) == 8u32);
        assert(bswap_u32(0x12345678u32) == 0x78563412u32);
        let _ = clz_u64(1u64);

        // 2. Resumable coroutine fiber (exercises Win64 glo3_switch, TEB StackBase/Limit, posix_memalign + glo3_win_free!)
        let g = generator(fn() -> i64 / {Yield<i64, i64>} {
            let x = yield(10);
            let y = yield(x + 5);
            y * 2
        });
        let s1 = resume(g, 0);
        let r_final = match(s1) {
            GeneratorStep::Yielded { value: v1, rest: g2 } =>
                assert(v1 == 10);
                match(resume(g2, 20)) {
                    GeneratorStep::Yielded { value: v2, rest: g3 } =>
                        assert(v2 == 25);
                        match(resume(g3, 30)) {
                            GeneratorStep::Complete(v3) => v3,
                            _ => 0
                        },
                    _ => 0
                },
            _ => 0
        };
        assert(r_final == 60);

        // 3. Effect-polymorphic std::task::run_inline (with Console effect!)
        let t_res = run_inline(fn() -> i64 / {std::task::Spawn<i64>, std::task::TaskControl<i64>, std::host::Console} {
            let t = spawn(fn() -> i64 { 21 * 2 });
            match(join(t)) { Ok(v) => v, Err(_) => 0 }
        });
        assert(t_res == 42);

        println((String::from("win-fx-ok cur=") + cur + " gen=" + r_final + " task=" + t_res).as_str())
    })
}
"@ | Set-Content -Encoding UTF8 $src
        & $Glorious native $src -o $exe --library $LibDir --stats
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) { throw "native compile failed (exit=$LASTEXITCODE)" }
        $out = (& $exe | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "exe exited with $LASTEXITCODE" }
        if ($out -ne "win-fx-ok cur=42 gen=60 task=42") { throw "unexpected stdout: '$out'" }
        Pass "native exe effects+fibers+intrinsics+task -> $out"
    }

    # Test 3: std::host Windows OS operations (files, atomic rename, stat, list_dir, args, env, random_bytes, run_process)
    Run-Check "native exe: std::host OS operations on Windows" {
        $src = Join-Path $Work "win_host.glorious"
        $exe = Join-Path $Work "win_host.exe"
        $subDir = Join-Path $Work "host_dir"
        @"
use std::vec::{Vec};
use std::host::{
    run_host, println, args, env, make_dir, write_file, write_file_atomic,
    read_file, file_metadata, Metadata, list_dir, random_bytes, run_process
};

fn main() {
    run_host({
        let av = match(args()) { Ok(v) => v, Err(_) => Vec::new() };
        assert(av.len() >= 2);
        let dir = clone(&av[1]);
        let _ = make_dir(clone(&dir));
        let fpath = clone(&dir) + "/sample.txt";
        assert(match(write_file(clone(&fpath), String::into_bytes(String::from("first")))) { Ok(_) => true, Err(_) => false });
        // Overwrite via atomic rename (tests MoveFileExA MOVEFILE_REPLACE_EXISTING!)
        assert(match(write_file_atomic(clone(&fpath), String::into_bytes(String::from("second-win")))) { Ok(_) => true, Err(_) => false });
        let bytes = match(read_file(clone(&fpath))) { Ok(b) => b, Err(_) => Vec::new() };
        let txt = match(String::from_utf8(bytes)) { Ok(s) => s, Err(_) => String::new() };
        assert(txt.as_str() == "second-win");
        let meta = match(file_metadata(clone(&fpath), true)) { Ok(m) => m, Err(_) => abort("stat failed") };
        assert(Metadata::is_file(meta) and { Metadata::len(meta) == 10u64 });
        let entries = match(list_dir(clone(&dir))) { Ok(v) => v, Err(_) => Vec::new() };
        assert(entries.len() == 1 and { entries[0].as_str() == "sample.txt" });
        let rnd = match(random_bytes(32usize)) { Ok(b) => b, Err(_) => Vec::new() };
        assert(rnd.len() == 32usize);
        let ev = match(env(String::from("GLORIOUS_WIN_TEST_VAR"))) { Ok(Some(v)) => v, _ => String::new() };
        assert(ev.as_str() == "ok123");
        let pr = match(run_process(String::from("cmd.exe"), Vec::from_array([String::from("/c"), String::from("echo subproc-ok")]), Vec::new())) {
            Ok(r) => r,
            Err(_) => abort("run_process failed")
        };
        assert(pr.code == 0i32);
        let pout = match(String::from_utf8(pr.stdout)) { Ok(s) => s, Err(_) => String::new() };
        assert(pout.as_str().contains("subproc-ok"));
        println("win-host-ok")
    })
}
"@ | Set-Content -Encoding UTF8 $src
        & $Glorious native $src -o $exe --library $LibDir --stats
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) { throw "native compile failed (exit=$LASTEXITCODE)" }
        $env:GLORIOUS_WIN_TEST_VAR = "ok123"
        $out = (& $exe $subDir | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "exe exited with $LASTEXITCODE" }
        if ($out -ne "win-host-ok") { throw "unexpected stdout: '$out'" }
        Pass "native exe std::host (files/atomic-rename/stat/list_dir/args/env/rng/run_process) -> $out"
    }

    # Test 4: Cached rebuild hit check
    Run-Check "native exe: warm cache hit" {
        $src = Join-Path $Work "win_hello.glorious"
        $exe2 = Join-Path $Work "win_hello_cached.exe"
        & $Glorious native $src -o $exe2 --library $LibDir --stats
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe2)) { throw "cached compile failed" }
        $out = (& $exe2 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or $out -ne "win-hello fib10=55 sum=143") { throw "cached exe output mismatch: '$out'" }
        Pass "warm cache rebuild + execute -> $out"
    }

    # Test 5: Native Windows std::reactor (WSAPoll + EventFd + TimerFd + TCP echo + reactor_pool + .await)
    Run-Check "native exe: std::reactor (Epoll/EventFd/TimerFd, TCP echo, pool, .await)" {
        $src = Join-Path $Work "win_reactor.glorious"
        $exe = Join-Path $Work "win_reactor.exe"
        @"
use std::reactor::{
    ReactorDriver, Epoll, EventFd, TimerFd, EPOLLIN, EBADF,
    Reactor, AsyncSleep, AsyncIo, sleep_ms, spawn_fiber, run_reactor, run_reactor_pool,
    SendAsyncTask, send_async_task, monotonic_now_ns
};
use std::time::{Sleep, Clock};
use std::net::{Net, TcpListener, TcpStream, SocketAddr, IpAddr, Ipv4Addr, Shutdown};
use std::task::{Task, spawn_task, join2};
use std::thread::{spawn_os, join_os};
use std::c::{malloc, free};
use std::intrinsics::{ptr_read, ptr_write};
use std::vec::{Vec};

extern "C" {
    fn glo_abi_epoll_create() -> i32;
    fn glo_abi_epoll_wait(epfd: i32, evs: usize, toks: usize, maxevents: i32, timeout_ms: i32) -> i32;
    fn glo_abi_reactor_write(fd: i32, buf: usize, n: usize) -> isize;
    fn glo_abi_close(fd: i32) -> i32;
    fn glo_abi_sleep_ns(secs: i64, nanos: i64);
    fn __errno_location() -> usize;
}

fn main() {
    // 1. Direct Epoll + EventFd + TimerFd + EBADF validation
    let mut drv = match(ReactorDriver::try_new()) { Ok(d) => d, Err(_) => abort("drv") };
    let bad_neg = match(ReactorDriver::try_register_fd(&mut drv, 0i32 - 1i32, EPOLLIN)) {
        Ok(_) => false,
        Err(e) => e.code == EBADF
    };
    let bad_closed = match(ReactorDriver::try_register_fd(&mut drv, 999999i32, EPOLLIN)) {
        Ok(_) => false,
        Err(e) => e.code == EBADF
    };
    assert(bad_neg and { bad_closed });

    let ep = match(Epoll::new()) { Ok(e) => e, Err(_) => abort("ep") };
    let efd = match(EventFd::new(0u32, true)) { Ok(e) => e, Err(_) => abort("efd") };
    let tfd = match(TimerFd::new()) { Ok(t) => t, Err(_) => abort("tfd") };
    assert(match(Epoll::add(&ep, EventFd::as_raw_fd(&efd), EPOLLIN, 777u64)) { Ok(_) => true, Err(_) => false });
    assert(match(EventFd::notify(&efd, 5u64)) { Ok(_) => true, Err(_) => false });
    let evs = match(Epoll::wait(&ep, 4usize, 500i32)) { Ok(v) => v, Err(_) => abort("wait") };
    assert(Vec::len(&evs) == 1 and { (*Vec::index(&evs, 0)).token == 777u64 });
    let drained = match(EventFd::drain(&efd)) { Ok(n) => n, Err(_) => abort("drain") };
    assert(drained == 5u64);
    discard(TimerFd::arm_abs_ns(&tfd, monotonic_now_ns() + 5000000));
    discard(TimerFd::disarm(&tfd));

    // 2. Concurrent TCP echo + postfix .await inside run_reactor
    let echoed = run_reactor(fn() -> i64 / {Reactor, AsyncSleep, Sleep, Clock, Net, AsyncIo, Console} {
        let listener = match(TcpListener::bind("127.0.0.1:0")) { Ok(l) => l, Err(_) => abort("bind") };
        let port = match(TcpListener::local_addr(&listener)) { Ok(a) => SocketAddr::port(a), Err(_) => abort("local") };
        let srv_task = spawn_task {
            let l = listener;
            let (mut cs, _peer) = match(TcpListener::accept(&l)) { Ok(p) => p, Err(_) => abort("acc") };
            let req = match(TcpStream::read(&mut cs, 64usize)) { Ok(b) => b, Err(_) => abort("srd") };
            assert(match(TcpStream::write_all(&mut cs, &req)) { Ok(_) => true, Err(_) => false });
            discard(TcpStream::shutdown(&cs, Shutdown::Both));
            Vec::len(&req) as i64
        };
        let client_task = spawn_task {
            let addr = SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), port);
            let mut s = match(TcpStream::connect_addr(addr)) { Ok(x) => x, Err(_) => abort("conn") };
            let msg = String::from("win-reactor-echo").into_bytes();
            let n = Vec::len(&msg);
            assert(match(TcpStream::write_all(&mut s, &msg)) { Ok(_) => true, Err(_) => false });
            let got = match(TcpStream::read_exact(&mut s, n)) { Ok(b) => b, Err(_) => abort("rd") };
            let txt = match(String::from_utf8(got)) { Ok(t) => t, Err(_) => abort("utf8") };
            assert(txt.as_str() == "win-reactor-echo");
            discard(TcpStream::shutdown(&s, Shutdown::Both));
            n as i64
        };
        let (s_len, c_len) = join2(srv_task, client_task);
        let aw = spawn_task { sleep_ms(10u64); 42 }.await;
        assert(s_len == 16 and { aw == 42 });
        c_len
    });
    assert(echoed == 16);

    // 3. Multi-threaded reactor pool (2 worker threads x 4 concurrent sleeps)
    let mut ptasks: Vec<SendAsyncTask<i64>> = Vec::new();
    let mut i = 1;
    while({ i <= 8 }) {
        let v = i;
        Vec::push(&mut ptasks, send_async_task(fn() -> i64 / {Reactor, AsyncSleep, Sleep, Clock, Net, AsyncIo, Console} {
            sleep_ms(30u64);
            v * 10
        }));
        i = i + 1
    };
    let pres = run_reactor_pool(2usize, ptasks);
    let mut psum = 0;
    let mut j = 0usize;
    while({ j < Vec::len(&pres) }) { psum = psum + *Vec::index(&pres, j); j = j + 1usize };
    assert(psum == 360);

    // 4. Regression: closing EventFd before Epoll::delete detaches it so reused FD slots cannot be hijacked
    let ep2 = match(Epoll::new()) { Ok(e) => e, Err(_) => abort("ep2") };
    let efd1 = match(EventFd::new(0u32, true)) { Ok(e) => e, Err(_) => abort("efd1") };
    assert(match(Epoll::add(&ep2, EventFd::as_raw_fd(&efd1), EPOLLIN, 111u64)) { Ok(_) => true, Err(_) => false });
    discard(efd1);
    let efd2 = match(EventFd::new(0u32, true)) { Ok(e) => e, Err(_) => abort("efd2") };
    assert(match(EventFd::notify(&efd2, 1u64)) { Ok(_) => true, Err(_) => false });
    let stale_evs = match(Epoll::wait(&ep2, 4usize, 0i32)) { Ok(v) => v, Err(_) => abort("stale_wait") };
    assert(Vec::len(&stale_evs) == 0);
    assert(match(Epoll::add(&ep2, EventFd::as_raw_fd(&efd2), EPOLLIN, 222u64)) { Ok(_) => true, Err(_) => false });
    let new_evs = match(Epoll::wait(&ep2, 4usize, 500i32)) { Ok(v) => v, Err(_) => abort("new_wait") };
    assert(Vec::len(&new_evs) == 1 and { (*Vec::index(&new_evs, 0)).token == 222u64 });
    discard(EventFd::drain(&efd2));

    // 5. Regression: cross-thread wakeup stress (no wake_pending wedge)
    let ep3 = match(Epoll::new()) { Ok(e) => e, Err(_) => abort("ep3") };
    let efd3 = match(EventFd::new(0u32, true)) { Ok(e) => e, Err(_) => abort("efd3") };
    let efd3_raw = EventFd::as_raw_fd(&efd3);
    assert(match(Epoll::add(&ep3, efd3_raw, EPOLLIN, 333u64)) { Ok(_) => true, Err(_) => false });
    let notifier = spawn_os(fn() -> i64 {
        let mut n = 0;
        unsafe {
            let buf = malloc(8usize);
            ptr_write(buf, 32, 1);
            ptr_write(buf + 4usize, 32, 0);
            while({ n < 64 }) {
                let w = glo_abi_reactor_write(efd3_raw, buf, 8usize);
                assert(w == 8isize);
                if(n % 4 == 0) { glo_abi_sleep_ns(0, 1000000) };
                n = n + 1
            };
            free(buf)
        };
        n
    });
    let mut got_wakes = 0u64;
    while({ got_wakes < 64u64 }) {
        let wevs = match(Epoll::wait(&ep3, 4usize, 2000i32)) { Ok(v) => v, Err(_) => abort("xthread_wait") };
        assert(Vec::len(&wevs) >= 1 and { (*Vec::index(&wevs, 0)).token == 333u64 });
        let d = match(EventFd::drain(&efd3)) { Ok(v) => v, Err(_) => abort("xthread_drain") };
        got_wakes = got_wakes + d
    };
    assert(join_os(notifier) == 64);

    // 6. Regression: closing epfd from another thread wakes blocked epoll_wait(..., -1) with EBADF
    let ep4 = unsafe { glo_abi_epoll_create() };
    assert(ep4 >= 0i32);
    let waiter = spawn_os(fn() -> i64 {
        unsafe {
            let evb = malloc(16usize);
            let tkb = malloc(32usize);
            let rc = glo_abi_epoll_wait(ep4, evb, tkb, 4i32, 0i32 - 1i32);
            let err = ptr_read<i64>(__errno_location(), 32);
            free(evb);
            free(tkb);
            if(rc < 0i32) { err } else { 0 }
        }
    });
    unsafe {
        glo_abi_sleep_ns(0, 25000000);
        assert(glo_abi_close(ep4) == 0i32)
    };
    assert(join_os(waiter) == EBADF);

    println((String::from("win-reactor-ok echoed=") + echoed + " pool=" + psum + " wakes=" + (got_wakes as i64)).as_str())
}
"@ | Set-Content -Encoding UTF8 $src
        & $Glorious native $src -o $exe --library $LibDir --stats
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) { throw "reactor native compile failed (exit=$LASTEXITCODE)" }
        $out = (& $exe | Out-String).Trim()
        if ($LASTEXITCODE -ne 0) { throw "reactor exe exited with $LASTEXITCODE" }
        if ($out -ne "win-reactor-ok echoed=16 pool=360 wakes=64") { throw "unexpected reactor stdout: '$out'" }
        Pass "native exe std::reactor (Epoll/EventFd/TimerFd/TCP/.await/pool/regressions) -> $out"
    }

    Write-Host "`n--- [3] End-to-end glorious-build.exe package (native C + embed + for + Debug + +=) ---"

    Run-Check "glorious-build.exe run & test on multi-file native+embed package" {
        $pkgDir = Join-Path $Work "win_pkg_smoke"
        New-Item -ItemType Directory -Force -Path (Join-Path $pkgDir "src"), (Join-Path $pkgDir "native"), (Join-Path $pkgDir "tests") | Out-Null

        $utf8NoBom = [System.Text.UTF8Encoding]::new($false)

        $toml = @"
[package]
name = "win_pkg_smoke"
version = "0.1.0"

[native]
sources = ["native/math.c"]

[target.linux.native]
defines = ["WIN_BONUS=999"]

[target.windows.native]
defines = ["WIN_BONUS=10"]
"@
        [System.IO.File]::WriteAllText((Join-Path $pkgDir "Glorious.toml"), $toml, $utf8NoBom)

        $mathC = @"
#include <stdint.h>
#ifndef WIN_BONUS
#define WIN_BONUS 0
#endif
int64_t add_native(int64_t a, int64_t b) {
    return a + b + WIN_BONUS;
}
"@
        [System.IO.File]::WriteAllText((Join-Path $pkgDir "native\math.c"), $mathC, $utf8NoBom)

        [System.IO.File]::WriteAllText((Join-Path $pkgDir "src\hello.txt"), "hello-win", $utf8NoBom)

        $helperGlo = @"
extern "C" {
    fn add_native(a: i64, b: i64) -> i64;
}

pub struct Summary {
    pub native_val: i64,
    pub loop_sum: i64,
    pub byte_len: usize
}
impl Debug for Summary {}

pub fn compute_loop() -> i64 {
    let mut total = 0i64;
    for(0i64..5i64) { i => total += i };
    total
}

pub fn call_add_native(a: i64, b: i64) -> i64 {
    unsafe { add_native(a, b) }
}
"@
        [System.IO.File]::WriteAllText((Join-Path $pkgDir "src\helper.glorious"), $helperGlo, $utf8NoBom)

        $mainGlo = @"
pub mod helper;

use std::host::{run_host, println};
use std::comptime::{embed_str, embed_bytes};
use helper::{Summary, compute_loop, call_add_native};

const HELLO_STR: &str = embed_str("hello.txt");
const HELLO_BYTES: &[u8] = embed_bytes("hello.txt");

#[test]
fn test_native_and_embed() {
    assert(call_add_native(12, 20) == 42);
    assert(compute_loop() == 10);
    assert(HELLO_STR == "hello-win");
    assert(HELLO_BYTES.len() == 9usize);
    assert(HELLO_BYTES[0] == 104u8);
}

fn main() {
    run_host({
        let nv = call_add_native(12, 20);
        let ls = compute_loop();
        let sum = Summary { native_val: nv, loop_sum: ls, byte_len: HELLO_BYTES.len() };
        println((String::from("win-pkg-ok ") + HELLO_STR + " " + format_debug(&sum).as_str()).as_str())
    })
}
"@
        [System.IO.File]::WriteAllText((Join-Path $pkgDir "src\main.glorious"), $mainGlo, $utf8NoBom)

        $testGlo = @"
use std::host::{run_host, exit};
extern "C" {
    fn add_native(a: i64, b: i64) -> i64;
}
fn main() {
    run_host({
        let mut s = 0i64;
        for(0i64..5i64) { i => s += i };
        let nv = unsafe { add_native(12, 20) };
        if(nv == 42 and { s == 10 }) { exit(0i32) } else { exit(1i32) }
    })
}
"@
        [System.IO.File]::WriteAllText((Join-Path $pkgDir "tests\pkg_test.glorious"), $testGlo, $utf8NoBom)

        Push-Location $pkgDir
        try {
            $runOut = (& $GloriousBuild run | Out-String).Trim()
            if ($LASTEXITCODE -ne 0) { throw "glorious-build.exe run failed (exit=$LASTEXITCODE, out='$runOut')" }
            $expected = "win-pkg-ok hello-win helper::Summary { native_val: 42, loop_sum: 10, byte_len: 9 }"
            if ($runOut -ne $expected) { throw "glorious-build.exe run stdout mismatch:`n  expected: '$expected'`n  got:      '$runOut'" }
            Pass "glorious-build.exe run -> $runOut"

            $testOut = (& $GloriousBuild test | Out-String).Trim()
            if ($LASTEXITCODE -ne 0) { throw "glorious-build.exe test failed (exit=$LASTEXITCODE, out='$testOut')" }
            if ($testOut -notmatch "2 passed; 0 failed") {
                throw "glorious-build.exe test missing '2 passed; 0 failed': $testOut"
            }
            Pass "glorious-build.exe test -> 2 passed; 0 failed"
        } finally {
            Pop-Location
        }
    }

    Write-Host "`n--- [4] Windows installer (install.ps1) syntax, dry-run & offline local zip E2E ---"

    Run-Check "install.ps1 syntax, sync, -DryRun & offline -FromLocal" {
        $siteInst = Join-Path $RepoRoot "docs\site\install.ps1"
        $relInst  = Join-Path $RepoRoot "tests\release\install.ps1"
        foreach ($ps in @($siteInst, $relInst)) {
            $tokens = $null
            $errors = $null
            [void][System.Management.Automation.Language.Parser]::ParseFile($ps, [ref]$tokens, [ref]$errors)
            if ($errors.Count -gt 0) { throw "parse error in ${ps}: $($errors -join '; ')" }
        }
        if ((Get-Content -LiteralPath $siteInst -Raw) -ne (Get-Content -LiteralPath $relInst -Raw)) {
            throw "docs/site/install.ps1 and tests/release/install.ps1 are out of sync!"
        }

        $psBin = if (Get-Command pwsh -ErrorAction SilentlyContinue) { "pwsh" } else { "powershell" }
        & $psBin -NoProfile -ExecutionPolicy Bypass -File $siteInst -DryRun -NoModifyPath | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "install.ps1 -DryRun failed (exit=$LASTEXITCODE)" }

        # Build a local zip matching the CI release layout and install into an isolated GloriousHome
        $stageDir = Join-Path $Work "win-zip-stage"
        New-Item -ItemType Directory -Force -Path (Join-Path $stageDir "bin"), (Join-Path $stageDir "compiler\runtime") | Out-Null
        foreach ($tool in $toolEntries) {
            Copy-Item -LiteralPath $tool.Path -Destination (Join-Path $stageDir "bin\$($tool.Name)") -Force
        }
        Copy-Item -LiteralPath $RtPath -Destination (Join-Path $stageDir "compiler\runtime\libglorious_rt_win64.a") -Force
        Copy-Item -Path $LibDir -Destination (Join-Path $stageDir "library") -Recurse -Force

        $zipFile = Join-Path $Work "glorious-windows-x86_64.zip"
        Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $zipFile -Force
        $zipHash = (Get-FileHash -LiteralPath $zipFile -Algorithm SHA256).Hash.ToLowerInvariant()
        Set-Content -LiteralPath "$zipFile.sha256" -Value "$zipHash  glorious-windows-x86_64.zip" -Encoding ASCII

        $fakeHome = Join-Path $Work "glorious-home"
        & $psBin -NoProfile -ExecutionPolicy Bypass -File $siteInst -FromLocal $zipFile -GloriousHome $fakeHome -NoModifyPath
        if ($LASTEXITCODE -ne 0) { throw "install.ps1 -FromLocal failed (exit=$LASTEXITCODE)" }

        foreach ($tool in $toolEntries) {
            $installedExe = Join-Path $fakeHome "bin\$($tool.Name)"
            if (-not (Test-Path -LiteralPath $installedExe)) {
                throw "install.ps1 did not install $($tool.Name) into $fakeHome\bin"
            }
        }
        $gCmd = Join-Path $fakeHome "bin\glorious.cmd"
        if (-not (Test-Path -LiteralPath $gCmd)) {
            throw "install.ps1 did not create glorious.cmd in $fakeHome\bin"
        }
        $cmdVer = (& cmd.exe /c "`"$gCmd`" --version" 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($cmdVer)) {
            throw "installed glorious.cmd --version failed (exit=$LASTEXITCODE, out='$cmdVer')"
        }
        Pass "install.ps1 syntax, -DryRun, -FromLocal (all 7 .exe + glorious.cmd -> $cmdVer)"
    }

} finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $Work
}

Write-Host "`nwindows-smoke: $script:Passed passed, $script:Failed failed"
if ($script:Failed -gt 0) {
    exit 1
}
exit 0
