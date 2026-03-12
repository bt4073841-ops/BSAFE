# GitHub fresh start (blow away history, push current as 0.0.0.1)

Use this when you want to replace all remote branches (e.g. `master`, `main`, or any other) with a single clean history containing only the current working tree, and with all product versions set to **0.0.0.1**.

**Prerequisites:** All version numbers in the repo are already set to `0.0.0.1` (BSAFE CLI, Manager, Service, GUI, Installer, report payload). Commit or stash any local changes you want included before running the steps below.

---

## Option A: One new commit on top of current branch, then force-push

If you are on `master` (or `main`) and want to keep one commit that represents "fresh start" with the current tree:

```powershell
cd F:\BSAFE

# 1. Commit current state if not already committed
git add -A
git status
git commit -m "Fresh start: reset all versions to 0.0.0.1"

# 2. Replace remote history with your current branch (destructive)
git push origin master --force
# If your default branch is 'main' instead of 'master':
# git push origin main --force

# 3. (Optional) Delete other remote branches so only master/main exists
git fetch origin
git branch -r
# For each branch you want to remove, e.g.:
# git push origin --delete other-branch-name
```

---

## Option B: Orphan branch (no history), then replace remote

Creates a brand-new history with a single initial commit, then force-pushes it to replace the remote.

```powershell
cd F:\BSAFE

# 1. Commit everything you want in the fresh start
git add -A
git status
git commit -m "WIP for fresh start"   # if you have uncommitted changes

# 2. Create a new branch with no history (orphan)
git checkout --orphan fresh

# 3. Stage all files (same tree as current)
git add -A

# 4. Single initial commit
git commit -m "Fresh start: BSAFE 0.0.0.1"

# 5. Replace remote default branch with this (e.g. master)
git branch -D master
git branch -m master
git push origin master --force

# 6. (Optional) Delete other remote branches
git fetch origin
# git push origin --delete <branch-name>   # for each other branch

# 7. Set upstream
git branch --set-upstream-to=origin/master master
```

---

## After pushing

- On GitHub, the default branch (e.g. `master` or `main`) will show a single commit (Option B) or your latest commit (Option A) with the tree at version **0.0.0.1**.
- Any other remote branches (e.g. `develop`, `release/*`) will still exist unless you deleted them in step 3 (Option A) or step 6 (Option B).
- To make another branch (e.g. `main`) match `master`:  
  `git push origin master:main --force`

---

## Version locations updated to 0.0.0.1

| Location | Purpose |
|----------|---------|
| `BSAFE/src/main.cpp` | CLI `version` command |
| `BSAFE_Manager/src/main.cpp` | Manager API and UI version |
| `BSAFE_Service/src/service_main.cpp` | InstalledVersion / currentVersion defaults |
| `BSAFE/src/bsafe_report.cpp` | Report payload version to manager |
| `BSAFE_Installer/Product.wxs` | MSI product version and InstalledVersion registry |
| `BSAFE_GUI_WPF/BSAFE_GUI_WPF.csproj` | Assembly version (About, update check) |
| `BSAFE_GUI_WPF/MainWindow.xaml.cs` | Fallback version strings |
