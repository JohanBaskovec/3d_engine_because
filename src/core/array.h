#ifndef ENGINE_ARRAY_H
#define ENGINE_ARRAY_H

/* The number of elements of a fixed-size array (not a pointer). Counting
 * with this, rather than typing the number, keeps a count in step with its
 * array: Vulkan create-infos pair a pointer with a count everywhere, and a
 * stale count fails quietly on one driver and not another. */
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

#endif
