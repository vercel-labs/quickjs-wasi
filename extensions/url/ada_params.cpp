#include "ada_params.h"

#include "ada/ada.h"

extern "C" bool ada_search_params_at(ada_url_search_params params, size_t index,
                                     ada_string_pair* pair) {
    auto& result = *static_cast<ada::result<ada::url_search_params>*>(params);
    if (!result || index >= result->size()) return false;
    /* Not operator[], which returns a copy */
    const auto& entry = *(result->begin() + index);
    *pair = {{entry.first.data(), entry.first.length()},
             {entry.second.data(), entry.second.length()}};
    return true;
}
