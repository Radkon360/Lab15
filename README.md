# mqchat - A Two-Terminal Chat Program Using POSIX Message Queues

Name: Konrad Swierczek
Course: CPE-2600 Systems Programming, Lab 15 Final Project
Section: 111

## Purpose

`mqchat` lets two people (or two terminals on the same computer) chat with each other. Each person runs the program in their own terminal and types messages, and the other person sees them right away. I chose the "chat program between 2 terminals" idea and built it on a **POSIX message queue**, an IPC (inter-process communication) technique that we did not use in any earlier lab. Earlier labs used pipes, shared memory with semaphores, signals and sockets.

How message queues are used:

- Every user owns an **inbox**, a message queue named `/chat_<name>`.
- To talk to someone you `mq_send()` into **their** inbox, and you `mq_receive()` from your own.
- If the other person has not started the program yet, your messages **wait in their queue** and are delivered as soon as they start.
- Message queues have a **priority** for each message. A message that starts with `!` is sent with a higher priority, so the queue delivers it **before** older normal messages.

## Features

- Chat between two terminals on one machine (no network setup needed)
- `!message` sends an urgent message (higher queue priority, shown as `URGENT` and rings the terminal bell)
- Messages wait in the queue if the other person is not online yet
- Shows when the other person joins or leaves
- `/history` lists every message of the current session
- A transcript of the whole conversation is written to a log file
- Clean shutdown on `/quit`, Ctrl+D or Ctrl+C (the program removes its own queue)

## Course topics used

| Topic | Where |
|---|---|
| **POSIX message queues** (new): `mq_open`, `mq_send`/`mq_timedsend`, `mq_timedreceive`, `mq_getattr`, `mq_close`, `mq_unlink`, message priorities | `chat.c` |
| Threads and a mutex: a receiver thread prints incoming messages while the main thread reads the keyboard | `chat.c` |
| Signals: `sigaction` for a clean Ctrl+C | `chat.c` |
| `poll()` to wait for the keyboard without blocking forever | `chat.c` |
| Command-line arguments with `getopt` | `chat.c` |
| Dynamic memory: the message history grows with `realloc` and is freed at exit | `history.c` |
| File I/O: transcript log file | `chat.c` |
| Makefile, `.gitignore`, automated test script | `Makefile`, `test_chat.sh` |

## Files

| File | Purpose |
|---|---|
| `chat.c` | The program: command line, queues, threads, user commands |
| `history.c`, `history.h` | The growing list of messages (dynamic memory) |
| `Makefile` | `make` builds, `make test` runs the tests, `make memcheck` runs them under valgrind, `make clean` removes build files |
| `test_chat.sh` | Automatic test that runs two chat programs against each other |
| `.gitignore` | Ignores the compiled program, object files and log files |

## Build

    make

This builds the program `chat` with `-Wall -Wextra` and no warnings. It needs `gcc` and `make` on Linux or WSL (POSIX message queue support).

## Usage

Open **two terminals**. In the first:

    ./chat -n alice -p bob

In the second:

    ./chat -n bob -p alice

`-n` is your name and `-p` is the name of the person you want to talk to. Type a message and press Enter to send it.

### Options

| Option | Meaning |
|---|---|
| `-n <name>` | Your name (required). 1 to 16 letters, digits, `_` or `-` |
| `-p <name>` | The name of the person you are talking to (required) |
| `-l <file>` | Transcript file (default `chat_<your name>.log`) |
| `-c` | Remove an old leftover queue of yours before starting (see Troubleshooting) |
| `-h` | Show help |

### Commands while chatting

| Type | Result |
|---|---|
| `hello` | Sends a normal message |
| `!hurry up` | Sends an urgent message |
| `/history` | Shows all messages of this session |
| `/help` | Shows the list of commands |
| `/quit` | Leaves the chat (Ctrl+D and Ctrl+C also work) |

Messages can be up to 200 characters.

## Sample session

The screenshot below is a real run: alice is on the left and bob is on the right. Alice used `/help`, sent an urgent message with `!`, and checked `/history`. Bob received the urgent message marked `URGENT`.

![Two terminals running mqchat](screenshot.png)

Left terminal (alice):

    $ ./chat -n alice -p bob
    Chatting as alice with bob. Type /help for commands, /quit to leave.
    > 
    *** bob joined the chat
    > Hi Bob, can you review my lab?
    [11:26:57] bob: Sure, send it over.
    > !Deadline is tonight
    *** bob left the chat
    > /quit
    Goodbye.

Right terminal (bob):

    $ ./chat -n bob -p alice
    Chatting as bob with alice. Type /help for commands, /quit to leave.
    > 
    *** alice is online
    [11:26:56] alice: Hi Bob, can you review my lab?
    > Sure, send it over.
    [11:26:58] URGENT alice: Deadline is tonight
    > /history
    [11:26:56] alice: Hi Bob, can you review my lab?
    [11:26:57] bob: Sure, send it over.
    [11:26:58] URGENT alice: Deadline is tonight
    > /quit
    Goodbye.

### Messages for someone who is not online

If only alice is running and she sends two normal messages and then an urgent one, the messages wait in bob's queue. When bob starts, the urgent one arrives first because of its priority:

    $ ./chat -n bob -p alice
    Chatting as bob with alice. Type /help for commands, /quit to leave.
    > 
    [11:29:24] URGENT alice: Deadline is tonight
    > 
    [11:29:24] alice: Hi Bob
    > 
    [11:29:24] alice: Are you there?
    > 
    *** alice is online
    > /quit
    Goodbye.

### Transcript file

Everything is also written to `chat_<name>.log`:

    --- chat started: alice talking to bob ---
    2026-12-10 11:27:43 *** bob joined the chat
    2026-12-10 11:27:44 alice: Hi Bob, can you review my lab?
    2026-12-10 11:27:46 bob: Sure, send it over.
    2026-12-10 11:27:47 URGENT alice: Deadline is tonight
    2026-12-10 11:27:48 *** bob left the chat
    --- chat ended ---

## How it works

1. At startup each program creates (or opens) its own inbox queue `/chat_<name>` with `mq_open`.
2. A **receiver thread** waits in `mq_timedreceive` (it wakes every half second so it can notice a shutdown request) and prints each message as it arrives. A mutex keeps its output and the main thread's output from mixing.
3. The **main thread** uses `poll()` to wait for the keyboard, then sends each line to the other person's queue with `mq_timedsend`. The call waits at most one second if the other queue is full.
4. Each packet in a queue is a short text such as `M:alice:hello` (a message), `J:alice` (joined), `A:alice` (answer to a join) or `B:alice` (left).
5. On exit the program tells the other person it left, stops the thread, closes its queues, removes **its own** queue with `mq_unlink`, frees the history, and closes the log.

The other person's queue is only created when you actually send them a message, so that it can hold the message until they start.

## Testing

    make test

runs `test_chat.sh`, which starts two chat programs under made-up names and checks that:

- messages sent to someone who is not online are held in their queue and delivered when they start
- an urgent message is delivered before the older normal messages
- two running programs can send and receive in both directions, and `/history` and the transcript file are correct
- both programs exit normally
- bad command-line arguments are rejected

For memory errors and leaks:

    sudo apt install valgrind
    make memcheck

This runs the same tests under valgrind. I also built the program with the compiler's AddressSanitizer and LeakSanitizer (`-fsanitize=address,undefined`), and it reported no errors or leaks.

## Troubleshooting

- **`mq_open: Function not implemented` or `No such file or directory`**: the system does not support POSIX message queues. Ubuntu on WSL2 normally does.
- **Strange old messages at startup, or `The queue was made with other settings`**: a program that crashed can leave its queue behind. Start with `-c` (for example `./chat -n alice -p bob -c`) to remove your own old queue first.
- **A message you typed seems to disappear while a message arrives**: when a message arrives while you are typing, the terminal line is redrawn. The text you were typing is still there and is sent when you press Enter.
