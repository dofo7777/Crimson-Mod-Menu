# Refresh and Runtime Updates

Use refresh when the mod wants the host to request content again. Use replacement operations when the mod already has complete updated descriptors ready to submit.

These operations return 1 when the request is accepted and 0 when its identifiers, scope, or data fail validation. An accepted refresh schedules later content queries when the relevant view is needed.

## refresh

The arguments are mod_id, tab_key, and a CrimsonRefreshScope value.

| Scope | Value | mod_id | tab_key | Effect |
| --- | --- | --- | --- | --- |
| CRIMSON_REFRESH_MOD_LIST | 0 | Null or empty | Null or empty | Refresh mod list metadata |
| CRIMSON_REFRESH_MOD | 1 | Registered identity | Null or empty | Refresh the mod's cached presentation |
| CRIMSON_REFRESH_TABS | 2 | Registered identity | Null or empty | Request the tab list again |
| CRIMSON_REFRESH_TAB | 3 | Registered identity | Target tab key | Request that tab's content again |

For example, after changing a display mode in mod state, refresh the affected tab so its next query provides the appropriate controls. After changing available profiles, refresh the tab list when the set of tabs changes.

The current tab is retained by its key when available tabs change. If the mod hides the current tab, the menu returns to its first available tab. Keep tab keys stable across localization and content changes.

## update_item

Arguments are mod_id, tab_key, item_key, and new_item, a pointer to CrimsonModSettingItem.

This operation replaces the entire matching item, including its title, description, type, values, constraints, and flags. Populate every field the new item should retain. A null or empty new_item.key uses item_key. Explicitly matching the two keys keeps identity predictable.

The target must exist in loaded content. A null or empty tab_key searches the mod's loaded tabs and updates the first matching item. Supplying a specific tab is preferable when keys repeat across tabs.

The host copies the descriptor data during the call. A value change submitted this way updates presentation; the mod should apply the corresponding change to its own state as part of the same workflow.

## update_tab_content

Arguments are mod_id, tab_key, and new_content, a pointer to CrimsonModTabContent. Both identifiers must be populated.

A populated descriptor replaces the complete content of an already known tab. A null new_content invalidates the tab's loaded content and causes a later query. Keep get_tab_content capable of returning the same intended state.

When the tab list has yet to expose the target tab, an accepted request leaves content acquisition to the normal query flow. Keep the authoritative content in mod state so the next query supplies it.

## set_section_visible

Arguments are mod_id, tab_key, section_key, and visible. A positive visible value shows the section; zero hides it. A null or empty tab_key applies to matching loaded sections across the mod's tabs.

The operation updates existing loaded sections and returns 1 when a match is updated. Supply the intended state again when rebuilding content after a refresh.

## Choosing an operation

| Situation | Suitable operation |
| --- | --- |
| A progress value or status label changes | update_item |
| A custom row needs a new height | update_item with updated custom_height |
| A section's visibility changes | set_section_visible |
| A known tab gains or removes several settings | update_tab_content |
| Query callbacks should recalculate a tab | refresh with CRIMSON_REFRESH_TAB |
| The mod adds or removes tabs | refresh with CRIMSON_REFRESH_TABS |
| Mod names or descriptions need a new query | refresh with CRIMSON_REFRESH_MOD_LIST |

Keep update frequency appropriate to the information. A status value can change when its state changes, while a custom render callback can draw animation or rapidly changing visualization directly.
