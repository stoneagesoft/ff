  * Source: <https://github.com/seleznevae/libfort.git>
  * Commit: 41237162a9bd34a30a88069ee4e230584ae8d674 (Tue Jun 22 18:50:49 2021 +0300)
  * License: [MIT](https://github.com/seleznevae/libfort/blob/develop/LICENSE)
  * Local changes, marked `// FF->` … `// <-FF`:
    * `vector.c`: a vector grows by allocating, copying and freeing, not by
      `F_REALLOC`, which under `ft_set_memory_funcs()` copies the new size
      out of the old block, past its end; on failure the vector stays as it
      was instead of losing its data.
    * `fort_utils.h`, `fort_utils.c`: `F_UTF8DUP` is `fort_u8strdup()`,
      which copies through `F_MALLOC`, not `utf8dup()` with `malloc()`.
