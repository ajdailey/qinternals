# Symbol helper

The child process that reads symbols, in `symbol_helper.h`, `symbol_messages.h` and `symbols.h` of
[`native`](../README.md). `dbghelp.dll` and `msdia140.dll` parse images and PDBs of any origin. They
load only in this process, which has few rights, and never in the program that asks. There is no
lookup in the program itself, also when the helper cannot start.

What a helper taken over by a file it reads can still do:

- Choose the names shown for the files it reads later. `SymbolImage::origin` tells the images of
  Windows and Program Files from all others, so that a caller keeps a helper for each. An image
  whose folder other accounts can write to is not of the first group, since its PDB is searched
  there. `SymbolImage::path` is the final path for the first group, so a link does not choose the
  folder, and the folder is held while the image is open. When an image could be of the first group
  and that cannot be checked, `SymbolImage::Open` fails, as while a program shares the folder with
  nobody: otherwise any program could choose the helper for Windows' files. An image whose folder the
  user may not read is of the second group.
- Read the files that the user can read, use the network and, where a program does not shield itself,
  end the user's other unelevated programs.
- Use the clipboard, when the program that started it runs in a job.

`SymbolHelper::Start` starts the program's own executable with `--symbol-helper`.
`SymbolHelper::Ask` makes one lookup. [`enrich`](../../enrich/README.md#symbol-helper) decides when a
helper starts and ends.

## Start

| Part | Setting |
|---|---|
| Job | One process, 2 GiB, ended when the job's handle closes, no crash dialog. UI limits (clipboard, other programs' windows, desktop) only when the program itself is in no job: Windows refuses them inside another |
| Token | The program's own at low integrity, Administrators for refusal only, no privilege but `SeChangeNotifyPrivilege` |
| Handles | Two anonymous pipes, by list; an unnamed event and a second handle of each image are given later |
| Policies | No dynamic code, no DLL without a Microsoft signature, from a share or with a low label, no extension points, strict handle checks, no child process. `HelperProgram::kNoWindows` also refuses window calls |
| Environment | `SystemRoot`, `SystemDrive` and `windir` only |
| Access | An elevated run's helper opens to SYSTEM and Administrators only, since it holds images that only they may be able to read |

- `HelperProgram::kWindows` is for a program that imports `user32.dll`, whose load needs window
  calls.
- AddressSanitizer builds leave out the dynamic code and signature policies and keep `Path`.
- The process has no window and no console. It is suspended until it is in the job.

`ShieldThisProcess` runs before each start and closes this process to the helper:

| Run | Process | Token |
|---|---|---|
| Unelevated | Label that refuses every access from lower integrity | The same label |
| Elevated | Access list: SYSTEM and Administrators everything; the desktop's programs the basic facts and the wait | The same label |

The label is not used on an elevated process because it would refuse the desktop's own programs too.
What stays open to the helper:

- In both runs, on the program's threads: their basic facts, the wait and `THREAD_RESUME`.
- On an elevated process: `PROCESS_QUERY_LIMITED_INFORMATION` and `SYNCHRONIZE`.

A program without administrator rights cannot read which user an elevated QInternals runs as.

## Helper mode

`RunSymbolHelperWhenAsked` must be an entry point's second statement, after `ApplyLoaderRules`. It
returns no value for any other command line. The helper opens no settings, log, network or registry
key but the [feedback setting](symbols.md#windows-kits-feedback-setting), and checks the DLLs' hashes
itself. It refuses to run without both pipes or with more rights than low integrity.

## Messages

A message is a 16-byte header (mark, version, kind, identifier, body length) and a body. One request
is under way at a time, and the reply repeats its identifier. `ParseMessageHeader`,
`ParseRequestBody` and `ParseReplyBody` are pure functions that check every length against a limit;
`symbol_request` and `symbol_reply` fuzz them.

- The program takes a reply only when it is complete, in range and followed by nothing. An exit code
  is never a success.
- `VisibleText` marks hidden characters in a reply's text.
- `SymbolImage::Open` refuses a file that is not on a local drive or is no PE image, since the helper
  gets a handle that reads it with the program's rights. The PDB folder goes by path.
- `Ask` refuses an image folder or PDB folder whose name holds `;`, which separates search paths.

After a `HelperEnd` the process has been ended. The file asked about can be the cause only when the
end is not `kNoRequest`, and an earlier file of the same helper can be the cause too.

`Ask` blocks: call it on a worker. `Stop` ends the process from any thread.
