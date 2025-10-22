#include <linux/fs.h> // For struct file, file_path
#include <linux/kernel.h>
#include <linux/kthread.h>  // For ktread functions
#include <linux/ktime.h>    // For ktime_get, ktime_sub, ktime_to_ns
#include <linux/mm.h>       // For mm_struct, page table types/functions
#include <linux/mm.h>       // For vm_area_struct, mmap_read_lock/unlock
#include <linux/mm_types.h> // For find_vpid
#include <linux/module.h>
#include <linux/path.h>    // For d_path
#include <linux/pgtable.h> // For page table walk macros/functions
#include <linux/pid.h>     // For find_vpid
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>     // For get_task_mm, mmput
#include <linux/sched/signal.h> // For find_task_by_vpid, pid_task
#include <linux/slab.h>         // For kstrtoul, kmalloc/kfree
#include <linux/uaccess.h>      // For copy_from_user, kstrtoint_from_user

#define PROC_NAME "lkp25p3"

/* For p2.3 */
#define TARGET_PID 1

/* For p2.4 */
#define LOG_INTERVAL_MS 1000
#define SCAN_INTERVAL_MS 100
#define SIZE_4KB (4 * 1024)
#define SIZE_1GB (1L * 1024 * 1024 * 1024)
#define TOTAL_PAGES (SIZE_1GB / SIZE_4KB)

static unsigned long stats[TOTAL_PAGES];
static unsigned long allocated_address;
static char *access_frequency;
static struct mm_struct *task_mm_struct;
static mm_struct_locked;
static struct task_struct *scanner_kth, *logger_kth;

static unsigned long logger_count;

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Kavya Shekar");
MODULE_DESCRIPTION("ALKP P3: VA->PA translation kernel module");
 
/* Function assumes
* 1. the memory map lock has been acquired
* 2. pte_unmap function will be called after usage of the returned pte
*/
pte_t *get_pte(struct mm_struct *mm, unsigned long addr) {

    pgd_t *pgd;
    p4d_t *p4d;
    pud_t *pud;
    pmd_t *pmd;
    pte_t *ptep;

    /* The memory map is assumed to be held before the function call */
    pgd = pgd_offset(mm, addr);
    if (pgd_none(*pgd) || pgd_bad(*pgd)) {
        pr_info("[ALKP] VA=0x%lx -> PGD invalid or not present.\n", addr);
        return NULL;
    }

    p4d = p4d_offset(pgd, addr);
    if (p4d_none(*p4d) || p4d_bad(*p4d)) {
        pr_info("[ALKP] VA=0x%lx -> P4D invalid or not present.\n", addr);
        return NULL;
    }

    pud = pud_offset(p4d, addr);
    if (pud_none(*pud) || pud_bad(*pud)) {
        pr_info("[ALKP] VA=0x%lx -> PUD invalid or not present.\n", addr);
        return NULL;
    }

    pmd = pmd_offset(pud, addr);
    if (pmd_none(*pmd) || pmd_bad(*pmd)) {
        pr_info("[ALKP] VA=0x%lx -> PMD invalid or not present.\n", addr);
        return NULL;
    }

    // Check for huge pages (PMD level) - Skip PTE lookup if huge
    if (pmd_trans_huge(*pmd) || pmd_devmap(*pmd)) {
        pr_info("[ALKP] VA=0x%lx -> Maps to a huge page (PMD level)\n", addr);
        return NULL;
    }

    // Map the PTE page
    return pte_offset_kernel(pmd, addr);
}

/* p2.2: Logs the translation of VA to PA and the translation latency to kernel
* logs  */
static void log_va_to_pa(struct mm_struct *mm, unsigned long addr) {

    if (!mm) {
        pr_warn("[ALKP] No mm_struct provided.\n");
        return;
    }

    ktime_t start = ktime_get();

    // Lock the memory map for reading
    mmap_read_lock(mm);
    pte_t *ptep = get_pte(mm, addr);
    phys_addr_t pa;
    if (!ptep) {
        pr_info("[ALKP] VA=0x%lx -> PTE mapping failed.\n", addr);
    } else {

        pte_t pte = *ptep;
        if (pte_present(pte)) {
            pa = (phys_addr_t)(pte_pfn(pte) << PAGE_SHIFT) + (addr & ~PAGE_MASK);
        } else {
            pr_info("[ALKP] VA=0x%lx -> PTE not present.\n", addr);
        }
    }

    pte_unmap(ptep);
    mmap_read_unlock(mm);

    ktime_t end = ktime_get();
    s64 latency_ns = ktime_to_ns(ktime_sub(end, start));

    if (pa != 0) {
        pr_info("[ALKP]: ,0x%lx, 0x%llx, %lld\n", addr, (unsigned long long)pa,
            latency_ns);
    } else {
        pr_info("[ALKP] VA=0x%lx -> Translation failed (Latency: %lld ns)\n", addr,
            latency_ns);
    }
}

/* print formatted VMA flags in the given buffer */
static void format_vma_flags(char *buf, size_t len, unsigned long flags) {
    snprintf(buf, len, "%c%c%c%c", (flags & VM_READ) ? 'r' : '-',
        (flags & VM_WRITE) ? 'w' : '-', (flags & VM_EXEC) ? 'x' : '-',
        (flags & VM_SHARED) ? 's' : 'p');
}

/* p2.3: Print the VMA details of the target process */
static void print_task_vmas(struct task_struct *task) {

    if (!task) {
        pr_err("[ALKP] Task with PID %d not found.\n", TARGET_PID);
        return;
    }

    struct mm_struct *mm = get_task_mm(task);
    if (!mm) {
        pr_info("[ALKP] Process with PID %d has no mm_struct (kernel thread?).\n",
            TARGET_PID);
        return;
    }

    pr_info("[ALKP] Iterating VMAs for PID %d (%s)\n", task->pid, task->comm);

    char *path_buf = kmalloc(PATH_MAX, GFP_KERNEL);
    if (!path_buf) {
        pr_err("[ALKP] Failed to allocate memory for path buffer.\n");
        mmput(mm);
        return;
    }
    mmap_read_lock(mm);

    struct vm_area_struct *vma;
    VMA_ITERATOR(iter, mm, 0);

    int vma_count = 0;
    char flags_buf[5]; // rwxp + null terminator

    for_each_vma(iter, vma) {
        vma_count++;
        format_vma_flags(flags_buf, sizeof(flags_buf), vma->vm_flags);

        pr_info("[ALKP] VMA%d: [0x%08lx - 0x%08lx] (size: %lu KB)\n", vma_count,
            vma->vm_start, vma->vm_end, (vma->vm_end - vma->vm_start) / 1024);

        pr_info("[ALKP]       Permissions: %s\n", flags_buf);

        // Check if the VMA is file-backed
        if (vma->vm_file) {
            char *path_str = d_path(&vma->vm_file->f_path, path_buf, PATH_MAX);
            if (IS_ERR(path_str)) {
                pr_info("[ALKP]       Type: File-backed Mapping\n");
                pr_info("[ALKP]       File: <Error getting path: %ld>\n",
                    PTR_ERR(path_str));
            } else {
                pr_info("[ALKP]       Type: File-backed Mapping\n");
                pr_info("[ALKP]       File: %s\n", path_str);
            }
            pr_info("[ALKP]       Offset: 0x%lx\n", vma->vm_pgoff << PAGE_SHIFT);
        } else {
            if (vma->vm_start <= mm->start_brk && vma->vm_end >= mm->brk) {
                pr_info("[ALKP]       Type: Heap\n");
            } else if (vma->vm_start <= mm->start_stack &&
                vma->vm_end >= mm->start_stack) {
                    pr_info("[ALKP]       Type: Stack\n");
                } else {
                    pr_info("[ALKP]       Type: Anonymous Mapping\n");
                }
        }
    }

    // Release locks and memory
    mmap_read_unlock(mm);
    kfree(path_buf);
    mmput(mm);

    pr_info("Finished iterating %d VMAs for PID %d\n", vma_count, task->pid);
}

/* p2.4: Page level access frequency for the allocated memory */
static int scanner_thread(void *data) {

    // Sleep to allow for the `memalloc` pthreads to get initialized before
    // locking mmap
    msleep(LOG_INTERVAL_MS + LOG_INTERVAL_MS);

    mmap_read_lock(task_mm_struct);
    mm_struct_locked = 1;

    pr_info("[ALKP] access_scanner is running\n");
    for (int i = 0; i < TOTAL_PAGES; ++i)
        stats[i] = 0;

    unsigned long int addr = allocated_address;

    while (!kthread_should_stop()) {
        for (int i = 0; i < TOTAL_PAGES; ++i) {

            pte_t *ptep = get_pte(task_mm_struct, addr + i * SIZE_4KB);
            pte_t pte = *ptep;

            if (pte_present(pte)) {
                if (pte_young(pte)) {
                    pte = pte_mkold(pte);
                    set_pte_at(task_mm_struct, addr + i * SIZE_4KB, ptep, pte);
                    stats[i] += 1;
                }
            }

            pte_unmap(ptep);
        }

        msleep(SCAN_INTERVAL_MS);
    }

    pr_info("[ALKP] Finished tracking accesses.\n");
    return 0;
}

static int logger_thread(void *data) {

    pr_info("[ALKP] access_logger is running - %d\n", TOTAL_PAGES);

    while (!kthread_should_stop()) {

        for (int i = 0; i < TOTAL_PAGES; i++) {
            pr_info("[ALKP-access-logger] %d-%i: %d", logger_count, i, stats[i]);
            stats[i] = 0;
        }
        logger_count++;
        msleep(LOG_INTERVAL_MS);
    }
}

static ssize_t lkp_proc_write(struct file *file, const char __user *ubuf,
    size_t count, loff_t *ppos) {

        /* Read the input passed to the kernel module */
        if (*ppos > 0)
            return -EINVAL;
        char *kbuf = kmalloc(count + 1, GFP_KERNEL);
        if (!kbuf) {
            return -ENOMEM;
        }
        if (copy_from_user(kbuf, ubuf, count)) {
            return -EFAULT;
        }
        kbuf[count] = '\0';

        pr_warn("[ALKP] Input string: %d-%s-%d", count, kbuf, kbuf[count]);

        /* Convert string to unsigned long (virtual address)  */
        unsigned long input = -1;
        int ret = kstrtoul(kbuf, 0, &input);
        if (ret) {
            pr_warn("[ALKP] Failed to parse input VA string: '%s' (Error %d)\n", kbuf,
                ret);
            kfree(kbuf);
            return ret;
        }

        kfree(kbuf);
        pr_warn("[ALKP] Input: %lld", input);

        // if input = 0, print VMA details of PID 1
        if (input == 0) {
            struct task_struct *target_task;
            struct pid *pid_struct;

            /* Print VMA details of PID 1 */
            pr_info("Trigger received (value 0)\n");

            rcu_read_lock(); // rcu_read_lock() is needed for pid_task/find_vpid
            pid_struct = find_vpid(TARGET_PID);
            target_task = pid_task(pid_struct, PIDTYPE_PID);
            if (target_task) {
                get_task_struct(target_task); // increment usage count for task_struct
            }
            rcu_read_unlock();

            if (!target_task) {
                pr_err("Could not find task_struct for PID %d.\n", TARGET_PID);
                return -ESRCH;
            }
            print_task_vmas(target_task);
            put_task_struct(target_task); // decrement usage count for task_struct

        } 
        // if input != 0, start VA->PA translation + logging
        else {

            /* PA->VA address translation + logging translations */
            if (current->mm) {
                log_va_to_pa(current->mm, input);

                access_frequency = kmalloc(13 * TOTAL_PAGES, GFP_KERNEL);
                allocated_address = input;
                task_mm_struct = current->mm;
                logger_count = 0;

                // Force the scanner and logger kthreads on CPU 1 and 2
                // - to reduce the inteference with userspace process - memmalloc
                //
                // Pin the user space program on CPU 0
                // `$ taskset -c 0 ./memalloc`
                scanner_kth =
                    kthread_create_on_cpu(scanner_thread, NULL, 1, "access_scanner");
                if (!IS_ERR(scanner_kth)) {
                    wake_up_process(scanner_kth);
                }
                logger_kth =
                    kthread_create_on_cpu(logger_thread, NULL, 2, "access_logger");
                if (!IS_ERR(logger_kth)) {
                    wake_up_process(logger_kth);
                }

            } else {
                pr_warn("[ALKP] Cannot translate VA - current process (%d, %s) has no "
                    "mm_struct (kernel thread?).\n",
                    current->pid, current->comm);
                return -EINVAL;
            }
        }

        pr_info("[ALKP] Returning from proc file\n");

        // Advance file pointer
        *ppos += count;
        return count;
}

static const struct proc_ops lkp_proc_ops = {
    .proc_write = lkp_proc_write,
    .proc_lseek = default_llseek,
};

static int __init lkp_init(void) {

    proc_create(PROC_NAME, 0666, NULL, &lkp_proc_ops);
    pr_info("[ALKP] Module loaded, /proc/%s created.\n", PROC_NAME);
    return 0;
}

static void __exit lkp_exit(void) {

    if (scanner_kth)
        kthread_stop(scanner_kth);
    if (logger_kth)
        kthread_stop(logger_kth);

    if (access_frequency)
        kfree(access_frequency);
    if (mm_struct_locked)
        mmap_read_unlock(task_mm_struct);

    remove_proc_entry(PROC_NAME, NULL);
    pr_info("[ALKP] Module unloaded, /proc/%s removed.\n", PROC_NAME);
}

module_init(lkp_init);
module_exit(lkp_exit);
