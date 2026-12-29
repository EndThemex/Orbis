param(
  [string]$Port = "",
  [int]$Baud = 115200,
  [string[]]$NtpServers = @("ntp.aliyun.com", "cn.pool.ntp.org", "time.windows.com")
)

# 从 NTP 取权威 Unix 秒（不依赖电脑本机时钟是否准）。
# 只用标准 UDP 客户端，不需要额外模块或管理员权限。
function Get-NtpUnixSeconds([string]$Server) {
  $udp = New-Object System.Net.Sockets.UdpClient
  $udp.Client.ReceiveTimeout = 1500
  try {
    $req = New-Object byte[] 48
    $req[0] = 0x1B                      # LI=0, VN=3, Mode=3 (client)
    $ep = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Parse($Server), 123)
    [void]$udp.Send($req, 48, $ep)
    $remote = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
    $resp = $udp.Receive([ref]$remote)
    if ($resp.Length -lt 48) { throw "响应过短" }
    if (($resp[0] -band 0x07) -ne 4) { throw "不是 NTP server 响应" }
    if ($resp[1] -eq 0 -or $resp[1] -gt 15) { throw "Stratum 无效" }

    # Transmit Timestamp 在 40..47：32 位秒 + 32 位小数（NTP 纪元 1900-01-01）
    # 用 [long] 乘法而不是位运算：当前 NTP 秒数已超过 2^31，int 会溢出成负数
    $secs = [long]0
    for ($i = 40; $i -le 43; $i++) { $secs = $secs * 256 + [long]$resp[$i] }
    $unix = $secs - [long]2208988800      # 1900 → 1970
    if ($unix -lt [long]1577836800) { throw "返回时间早于 2020" }
    return $unix
  } finally {
    $udp.Close()
  }
}

$epoch = $null
foreach ($srv in $NtpServers) {
  try {
    $epoch = Get-NtpUnixSeconds $srv
    Write-Host "NTP 时间源：$srv"
    break
  } catch {
    Write-Host "NTP $srv 不可用：$($_.Exception.Message)"
  }
}

if ($null -ne $epoch) {
  # T<unix秒>：ESP 端按 TZ_STRING 转成本地时间，写系统时钟并落入 PCF85063 RTC
  $cmd = "T$epoch"
  $display = ([DateTimeOffset]::FromUnixTimeSeconds($epoch)).ToLocalTime().ToString('yyyy-MM-dd HH:mm:ss')
} else {
  $display = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
  $cmd = "TIME $display"
  Write-Host "警告：所有 NTP 服务器不可达，回退到电脑本机时间"
}

# 未指定端口时依次尝试所有串口，发一次命令看设备有没有回 "[TIME] synced"
$ports = if ($Port) { @($Port) } else { [System.IO.Ports.SerialPort]::GetPortNames() }
if (-not $ports) { Write-Host "未发现串口"; exit 1 }

foreach ($p in $ports) {
  try {
    $sp = New-Object System.IO.Ports.SerialPort $p, $Baud
    $sp.ReadTimeout = 100
    $sp.Open()
    Start-Sleep -Milliseconds 100
    [void]$sp.ReadExisting()          # 丢掉旧日志
    $sp.WriteLine($cmd)
    $resp = ""
    $deadline = (Get-Date).AddMilliseconds(800)
    while ((Get-Date) -lt $deadline) {
      $resp += $sp.ReadExisting()
      if ($resp -match '\[TIME\] synced') { break }
      Start-Sleep -Milliseconds 20
    }
    $sp.Close()
    if ($resp -match '\[TIME\] synced') {
      Write-Host "已校时并写入 RTC：$display ($p)"
      ($resp -split "`n" | Where-Object { $_ -match '\[TIME\] (synced|restored)' }) | ForEach-Object { Write-Host "  $($_.Trim())" }
      exit 0
    }
    if ($Port) { Write-Host "端口 $p 未响应校时命令，收到：$resp"; exit 1 }
  } catch {
    if ($Port) { Write-Host "打开 $p 失败：$($_.Exception.Message)"; exit 1 }
  }
}

Write-Host "没有串口响应校时命令（检查设备是否已烧录、串口是否被 monitor 占用）"
exit 1
