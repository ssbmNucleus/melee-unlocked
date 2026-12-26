/* Native archive loader scope. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_ARCHIVE_SCOPE_H
#define MU_ARCHIVE_SCOPE_H

/* Begin before looking up the size. End after all queued reads, including canceled reads, have
 * drained. A load evicted before dispatch ends its scope when dropping the queued entry. Calls
 * are paired in stack order on the simulation thread outside rollback. */
void mu_content_begin_archive(const char* path);
void mu_content_end_archive(const char* path);

#endif
