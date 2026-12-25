# Story AI — a tiny story chatbot written in pure Vela ✦

A real (tiny) GPT language model, built and trained **only with Vela
code** (`std/ai.vel` tiny_gpt: word embeddings + position embeddings +
transformer blocks with multi-head attention). It learns from simple
English stories and continues a story you start.

It is **not ChatGPT**. It is a baby brain (131,407 parameters) trained
on 250 short simple stories. Expect simple, sometimes silly English:
real words, real sentences, small mistakes. That is the honest magic
of a model this small — and every line of it is Vela you can read.

## Run it (from the repo root)

```bash
make
./vela projects/story-ai/train.vel        # train the brain (full run)
./vela projects/story-ai/chat.vel         # chat: type a story start
./vela projects/story-ai/chat.vel demo    # 3 automatic stories
```

Quick test training (worse stories, fast check it works):

```bash
./vela projects/story-ai/train.vel 300
```

Full training is 2500 steps and takes roughly **25-35 minutes** on a
normal laptop CPU (measured on our machine; yours may differ).
Loss prints every 100 steps — watch it go down. Training saves
`projects/story-ai/story-brain.vela-model` (weights + vocabulary).
`chat.vel` loads that file in a fresh program, so you can close
everything, come back tomorrow, and it still remembers.

Example chat:

```
You: Once upon a time, there was a little dog
<the brain continues the story...>
You: quit
```

Real measured run (2026-12-23): 2500 steps, loss 7.59 → ~3.78,
about 28 minutes total. A real generated story, verbatim:

> Once upon a time, there was a little dog named sam. One day. Tim
> wanted to play in a little girl named tim loved home with the
> park. The little girl named tim was a time, the cat was very
> scared and the bird was a little girl and the park...

Simple, story-shaped, imperfect — exactly what a 131k-parameter
brain trained on 250 tiny stories should sound like. Train longer
(`500 resume` chunks) or add data to improve it.

## Files

| File | What |
|---|---|
| `train.vel` | Pure Vela training: read stories → vocabulary → tiny GPT → save brain |
| `chat.vel` | Pure Vela chat/demo: load brain → continue your story word by word |
| `common.vel` | Shared word tokenizer + readable-text maker |
| `data/tinystories-small.txt` | 250 stories (see data credit below) |
| `story-brain.vela-model` | Created by training (not in git — it is big) |

## How it works, in plain words

1. Stories are cut into word tokens (`tom`, `saw`, `a`, `dog`, `.`).
2. The 750 most common words become the vocabulary.
3. Training shows the model 40 words and asks: *what word is next?*
   It guesses, measures how wrong it was (the loss), and adjusts
   its weights with Adam — 2500 times in a full run.
4. Chatting feeds your story start in and samples the next word,
   then the next, with a penalty for repeating itself.

## Data credit

Stories are a 250-story subset of **TinyStories** by Ronen Eldan and
Yuanzhi Li (Microsoft Research), from
https://huggingface.co/datasets/roneneldan/TinyStories
(file `TinyStoriesV2-GPT4-valid.txt`), licensed
**CDLA-Sharing-1.0**. Paper: https://arxiv.org/abs/2305.07759
The full dataset is much bigger; swap in more stories and raise the
steps in `train.vel` for a smarter brain.

## Make it smarter

- More steps: `./vela projects/story-ai/train.vel 8000`
- Bigger brain: raise `48` (dim) or `2` (blocks) in `train.vel`
  — slower training, better stories.
- More data: add stories to the data file (separate with
  `<|endoftext|>` on its own line).
