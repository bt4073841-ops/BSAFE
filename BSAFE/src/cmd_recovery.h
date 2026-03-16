#pragma once

struct Args;

int cmd_put_details(const Args& args);
int cmd_get_details(const Args& args);
int cmd_set_retention(const Args& args);
int cmd_set_backup_path(const Args& args);
int cmd_set_backup_credentials(const Args& args);
int cmd_set_repo_encrypt_password(const Args& args);
int cmd_delete_repo_encrypt_password(const Args& args);
int cmd_add_destination(const Args& args);
int cmd_delete_destination(const Args& args);
int cmd_list_destinations(const Args& args);
int cmd_add_user(const Args& args);
int cmd_uninstall_cleanup(const Args& args);
int cmd_plan_add(const Args& args);
int cmd_plan_update(const Args& args);
int cmd_plan_delete(const Args& args);
int cmd_plan_list(const Args& args);
int cmd_plan_run(const Args& args);
int cmd_store_bitlocker(const Args& args);
