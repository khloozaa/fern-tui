# Fern

**A terminal AI companion with a live, hand-drawn anime face, written in pure C++17.**

Fern runs entirely in your terminal. Her face is rendered procedurally (no image files), reacts to the conversation in real time, and her replies come from a local LLM through [Ollama](https://ollama.com). Everything runs on your machine.

![C++17](https://img.shields.io/badge/C%2B%2B-17-blue)
![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20macOS-lightgrey)
![License](https://img.shields.io/badge/license-MIT-green)
![Dependencies](https://img.shields.io/badge/dependencies-none-brightgreen)

<p align="center">
  <img src="docs/demo.gif" alt="Fern demo" width="800">
</p>

## Features

- **Procedural face.** Every pixel is computed each frame from signed-distance shapes (eyes, hair, blush, mouth) and drawn with truecolor half-block characters. No sprites, no assets.
- **Six emotions.** neutral, happy, sad, angry (a cute pout), surprised, love. The model tags each reply, and her face blends smoothly into the matching pose.
- **Feels alive.** She blinks, her gaze wanders, she looks toward the chat while you type, looks away while she "thinks", and her mouth moves while the reply streams in.
- **Streaming chat.** Replies appear token by token in a scrollable chat panel next to the face.
- **Zero dependencies.** The Ollama client is plain POSIX sockets with a tiny hand-written JSON/HTTP chunked parser. No libcurl, no JSON library.
- **Customizable.** Edit her personality in a text file, and switch hair and eye colors on the fly.

## How it works

```
keyboard ──► main loop (~20 FPS) ──► face renderer ──► terminal (left half)
                  │                        ▲
                  │ user message           │ emotion
                  ▼                        │
            chat thread ──► Ollama /api/chat (stream) ──► token stream
                                                              │
                                      tag parser: "[happy] hi!" ┘
                                      strips the tag, sets the emotion,
                                      shows the text (right half)
```

The system prompt asks the model to begin each reply with a tag such as `[happy]` or `[love]`. The program removes the tag from the visible text and uses it to drive the face.

## Requirements

- Linux or macOS
- A C++17 compiler (`g++` or `clang++`)
- [Ollama](https://ollama.com) installed and running
- A **truecolor** terminal (most modern ones: GNOME Terminal, Kitty, Alacritty, WezTerm, iTerm2, Windows Terminal via WSL) and a window of at least about 100x30

## Quick start

```bash
# 1. Get a model
ollama pull llama3.2:3b

# 2. Make sure Ollama is running
ollama serve            # skip if it already runs as a service

# 3. Build
git clone https://github.com/<your-username>/fern.git
cd fern
make

# 4. Chat
./bin/fern              # uses llama3.2:3b
./bin/fern mistral      # or any other Ollama model
```

Without `make`: `g++ -std=c++17 -O2 -pthread src/main.cpp -o bin/fern`

## Controls

| Input | Action |
|---|---|
| Type + `Enter` | Send a message |
| `/hair` | Cycle hair color (violet, blonde, pink, silver) |
| `/eyes` | Cycle eye color |
| `/new` | Clear the conversation memory |
| `/quit` | Exit |
| `PgUp` / `PgDn` | Scroll the chat |
| `Ctrl+C` | Exit |

## Customizing her personality

Fern reads `persona.txt` from the directory you run her in. If the file is missing or empty, a built-in default is used.

```bash
cp persona.example.txt persona.txt
# edit persona.txt, then:
./bin/fern
```

Write only the personality. The emotion-tag instructions are appended automatically, so you don't need to include them. Replace `YOUR_NAME` in the example with your own name before using it; the program does not substitute it for you.

## Configuration

These values are currently set in `src/main.cpp`:

| Setting | Value | Where |
|---|---|---|
| Ollama address | `127.0.0.1:11434` | `chatThread()` |
| Temperature | `0.8` | `startRequest()` |
| Context window | `4096` tokens | `startRequest()` |
| History sent per request | last 24 messages | `startRequest()` |
| Model kept loaded | `30m` (`keep_alive`) | `startRequest()` |

## Project structure

```
fern/
├── src/main.cpp           # renderer, Ollama client, chat UI, main loop
├── persona.example.txt    # example personality, copy to persona.txt
├── docs/                  # demo GIF
├── Makefile
└── LICENSE
```

## Troubleshooting

- **"can't reach Ollama"**: start it with `ollama serve`, and check that nothing blocks port 11434.
- **"terminal too small"**: maximize the window or reduce the font size.
- **Weird colors or blocks**: your terminal probably lacks truecolor support. Try another terminal.
- **Fern ignores the emotion tags or answers slowly**: small models follow formatting rules less reliably. Try a larger model, for example `./bin/fern llama3.1:8b`.

## Roadmap

- [ ] Configurable model options and Ollama host via flags
- [ ] Save and load conversation history
- [ ] More outfits and hairstyles
- [ ] Windows support

## A note on the companion persona

Fern is an AI character running on a local language model. The example persona is written to be sweet and wholesome, and the model can step out of character if the conversation becomes serious. Her "memory" is only the recent conversation and is cleared when you quit.

## License

MIT. See [LICENSE](LICENSE).
