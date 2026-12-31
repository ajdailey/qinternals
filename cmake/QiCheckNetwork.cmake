# ctest qi_network: cmake -DQI=<qi.exe> -P QiCheckNetwork.cmake. A PowerShell child opens a TCP
# listener on 127.0.0.1 with an ephemeral port and runs qi network -n -v -p <its PID>. Fails unless
# qi lists that listener as CSV after the header line with exit code 0, and refuses -p without its
# value with exit code 2. -n keeps the run from sending a DNS request.
set(work "${CMAKE_CURRENT_BINARY_DIR}/qi_network_check")
file(MAKE_DIRECTORY "${work}")
set(script "${work}/listener.ps1")
file(WRITE "${script}" [=[
param([string] $Qi, [string] $Out, [string] $Err)
$ErrorActionPreference = 'Stop'
$listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
$listener.Start()
try {
    $qiRun = Start-Process -FilePath $Qi -ArgumentList @('network', '-n', '-v', '-p', $PID) `
        -NoNewWindow -Wait -PassThru -RedirectStandardOutput $Out -RedirectStandardError $Err
    "port=$($listener.LocalEndpoint.Port) code=$($qiRun.ExitCode)"
} finally {
    $listener.Stop()
}
]=])
execute_process(
  COMMAND powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "${script}" -Qi
          "${QI}" -Out "${work}/out.txt" -Err "${work}/err.txt"
  RESULT_VARIABLE code OUTPUT_VARIABLE result ERROR_VARIABLE problem)
if(NOT code EQUAL 0 OR NOT result MATCHES "port=([0-9]+) code=([0-9]+)")
  message(FATAL_ERROR "the listener script exited ${code}: ${result}${problem}")
endif()
set(port "${CMAKE_MATCH_1}")
set(qi_code "${CMAKE_MATCH_2}")
file(READ "${work}/out.txt" out)
file(READ "${work}/err.txt" err)
if(NOT qi_code EQUAL 0)
  message(FATAL_ERROR "qi network -n -v -p <PID> exited ${qi_code}: ${out}${err}")
endif()
set(header "Process,PID,Protocol,Local address,Local port,Remote address,Remote port,State,Service,Created,Remote name")
if(NOT out MATCHES "^${header}\r?\n")
  message(FATAL_ERROR "qi network -n -v printed no header line:\n${out}")
endif()
if(NOT out MATCHES "\n[^,\r\n]+,[0-9]+,TCP,127\\.0\\.0\\.1,${port},0\\.0\\.0\\.0,0,LISTENING,[^,\r\n]*,[0-9T:Z-]*,\r?\n")
  message(FATAL_ERROR "qi network -n -v does not list the listener on port ${port}:\n${out}")
endif()

execute_process(COMMAND "${QI}" network -p RESULT_VARIABLE code OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
if(NOT code EQUAL 2 OR NOT err MATCHES "qi: -p needs a value\r?\nusage: qi ")
  message(FATAL_ERROR "qi network -p exited ${code}: ${out}${err}")
endif()
