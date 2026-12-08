/* Appended to drivers/mtd/ubi/build.c in the Z500 kernel build. */

/**
 * ubi_quiesce_mtd - stop wear-leveling before a one-way MTD write close
 * @mtd: physical device whose filesystem has already been remounted read-only
 *
 * Each started background operation finishes while the caller still permits
 * NAND writes. Queued work remains recoverable by the next UBI attach. The
 * caller must not hold its MTD operation lock while waiting here.
 */
int ubi_quiesce_mtd(struct mtd_info *mtd)
{
	struct ubi_device *ubi = NULL;
	int ret = 0;

	mutex_lock(&ubi_devices_mutex);
	for (int num = 0; num < UBI_MAX_DEVICES; num++) {
		ubi = ubi_get_device(num);
		if (!ubi)
			continue;
		if (ubi->mtd == mtd)
			break;
		ubi_put_device(ubi);
		ubi = NULL;
	}
	/* No attached UBI device can submit background work for this MTD. */
	if (!ubi)
		goto unlock;
	if (IS_ENABLED(CONFIG_MTD_UBI_FASTMAP)) {
		ret = -EOPNOTSUPP;
		goto put;
	}

	spin_lock(&ubi->wl_lock);
	ubi->thread_enabled = 0;
	spin_unlock(&ubi->wl_lock);
	if (ubi->bgt_thread) {
		kthread_stop(ubi->bgt_thread);
		ubi->bgt_thread = NULL;
	}

	/* Exclude synchronous WL workers while switching the device read-only. */
	down_write(&ubi->work_sem);
	spin_lock(&ubi->wl_lock);
	ubi->wl_quiesced = true;
	WRITE_ONCE(ubi->ro_mode, 1);
	spin_unlock(&ubi->wl_lock);
	up_write(&ubi->work_sem);
put:
	ubi_put_device(ubi);
unlock:
	mutex_unlock(&ubi_devices_mutex);
	return ret;
}
EXPORT_SYMBOL_GPL(ubi_quiesce_mtd);
