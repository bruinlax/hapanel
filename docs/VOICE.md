# One wake word, several apps

"Jarvis" belongs to the panel, not to one app. This page says who answers it now, and how it could reach a connected
assistant next. Only the first part is built.

## Now

| | Who answers |
|---|---|
| Home Assistant is connected | Home Assistant |
| It is not, and an API key is saved | OpenAI, with that key (what you say is sent there) |
| It is not, and there is no key | nobody: the panel says why |
| Settings > Panel > **Always answer with OpenAI** | OpenAI, also while Home Assistant is up; home commands still go to Home Assistant |

It is decided at the start of each turn, so an answer changes hands as soon as Home Assistant comes or goes. The app on the
screen does not matter. A turn begun on Home or the Dashboard shows on the Home Assistant screen, then goes back.

## Next: a connected assistant answers

What makes this different: an MCP server only answers its client. The panel cannot start a turn in Claude Code; something on
the computer has to be waiting for one. Two ways, for different needs:

1. **A `wait_for_voice` tool.** The assistant calls it when it has time; it returns when someone says "Jarvis" and speaks,
   with the words. Small to build (the panel queues the recording as for `listen`), works with every MCP client, and
   only works while an assistant is actually waiting.
2. **A small program that runs all the time** beside the MCP server (a "harness"). It waits for the panel, sends the words to a model with its
   own API key or to an agent on that computer, and speaks the answer. Always there, can use the computer's tools, and
   the key stays off the panel. It needs somewhere to run.

Suggested order of who answers once that exists: the harness when the Dashboard is on the screen and it is connected; otherwise
Home Assistant when it is up; otherwise the harness; otherwise the saved key. "Jarvis, ask <name> ..." could pick one by name.

To decide first:

- **Consent.** Today an assistant gets sound only after Allow. "Jarvis" would be the consent for that one turn: the same red
  microphone, one turn, no more. The first time, the panel should ask once per connected program whether it may answer the wake word.
- **What it may do.** Words spoken in a room can come from anyone in it, or from a television. An agent that can run commands
  should not treat them as its owner's orders without a check.
- **Which one**, when several are connected.
