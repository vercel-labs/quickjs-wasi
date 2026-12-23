/* Random access to search params, which ada's C API lacks. Its iterators copy the list. */
#ifndef ADA_PARAMS_H
#define ADA_PARAMS_H

#ifdef __cplusplus
extern "C" {
#endif

#include "ada/ada_c.h"

/* Returns false if there is no pair at `index`. The strings are borrowed. */
bool ada_search_params_at(ada_url_search_params params, size_t index, ada_string_pair *pair);

#ifdef __cplusplus
}
#endif

#endif
