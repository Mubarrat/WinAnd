param([Parameter(Mandatory = $true)][string]$Root)

$ErrorActionPreference = 'Stop'
$pending = [System.Collections.Generic.Stack[System.IO.DirectoryInfo]]::new()
$pending.Push([System.IO.DirectoryInfo]::new($Root))
while ($pending.Count) {
    $directory = $pending.Pop()
    if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Unexpected reparse point in extraction root: $directory"
    }
    foreach ($entry in $directory.EnumerateFileSystemInfos()) {
        $isDirectory = $entry.Attributes -band [IO.FileAttributes]::Directory
        if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            if ($isDirectory) {
                [IO.Directory]::Delete($entry.FullName, $false)
            } else {
                [IO.File]::Delete($entry.FullName)
            }
        } elseif ($isDirectory) {
            $pending.Push($entry)
        }
    }
}
