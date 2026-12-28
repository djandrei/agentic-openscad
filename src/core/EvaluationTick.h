#pragma once

// Agentic-OpenSCAD hook (see doc/agentic/upstream-merge.md). Script evaluation
// calls evaluation_tick() once per function call, loop iteration and module
// instantiation, so that a handler can stop a script that runs too long by
// throwing. Without a handler it does nothing.
#ifdef ENABLE_MCP

inline void (*evaluation_tick_handler)() = nullptr;

inline void evaluation_tick()
{
  if (evaluation_tick_handler) evaluation_tick_handler();
}

#else

inline void evaluation_tick()
{
}

#endif
