# 启动本地 SearXNG（Docker），供 Qlume web_search 的 fusion / searxng provider 使用
# 自动读取 Windows 系统代理，通过 host.docker.internal 让容器内 SearXNG 访问国外搜索引擎
$ErrorActionPreference = "Stop"
$name = "qlume-searxng"
$settings = Join-Path $PSScriptRoot "searxng\settings.yml"
if (-not (Test-Path $settings)) { throw "missing config: $settings" }

$proxyEnv = @()
$inet = Get-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings" -ErrorAction SilentlyContinue
if ($null -ne $inet -and $inet.ProxyEnable -eq 1 -and -not [string]::IsNullOrWhiteSpace($inet.ProxyServer)) {
    $first = ($inet.ProxyServer -split ';')[0]
    if ($first -match '=') { $first = ($first -split '=', 2)[1] }
    $first = $first -replace '^https?://', ''
    $port = ($first -split ':')[-1]
    if ($port -match '^\d+$') {
        $proxyUrl = "http://host.docker.internal:$port"
        $proxyEnv = @(
            "-e", "HTTP_PROXY=$proxyUrl",
            "-e", "HTTPS_PROXY=$proxyUrl",
            "-e", "http_proxy=$proxyUrl",
            "-e", "https_proxy=$proxyUrl",
            "-e", "NO_PROXY=localhost,127.0.0.1,host.docker.internal,so.com,.so.com,360.cn,.360.cn,bilibili.com,.bilibili.com,bilivideo.com,.bilivideo.com,hdslb.com,.hdslb.com,sina.com.cn,.sina.com.cn,chinaso.com,.chinaso.com",
            "-e", "no_proxy=localhost,127.0.0.1,host.docker.internal,so.com,.so.com,360.cn,.360.cn,bilibili.com,.bilibili.com,bilivideo.com,.bilivideo.com,hdslb.com,.hdslb.com,sina.com.cn,.sina.com.cn,chinaso.com,.chinaso.com"
        )
        Write-Output "System proxy detected, container proxy: $proxyUrl"
    }
} else {
    Write-Output "System proxy is off, SearXNG will access the network directly."
}

# 重建容器，确保新的代理环境变量生效（用 cmd 丢弃输出，避免 PS5 把 stderr 当异常）
cmd /c "docker rm -f $name >nul 2>&1"
$runArgs = @(
    "run", "-d", "--name", $name, "--restart", "unless-stopped",
    "-p", "127.0.0.1:8888:8080",
    "-v", "${settings}:/etc/searxng/settings.yml:ro"
) + $proxyEnv + @("searxng/searxng:latest")
docker @runArgs | Out-Null
if ($LASTEXITCODE -ne 0) { throw "docker run failed" }

for ($i = 0; $i -lt 20; $i++) {
    Start-Sleep -Seconds 1
    try {
        # 用 /healthz 探测就绪，避免像 /search 那样在启动阶段触发引擎请求导致超时被挂起
        $resp = Invoke-WebRequest -UseBasicParsing "http://127.0.0.1:8888/healthz" -TimeoutSec 5
        if ($resp.StatusCode -eq 200) {
            Write-Output "SearXNG ready: http://127.0.0.1:8888"
            exit 0
        }
    } catch {
        # 容器启动需要几秒，继续等待
    }
}
Write-Output "SearXNG start timeout, check: docker logs $name"
exit 1
