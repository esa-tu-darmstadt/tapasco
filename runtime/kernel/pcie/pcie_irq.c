/*
 * Copyright (c) 2014-2020 Embedded Systems and Applications, TU Darmstadt.
 *
 * This file is part of TaPaSCo 
 * (see https://github.com/esa-tu-darmstadt/tapasco).
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/device.h>
#include <linux/version.h>
#include <linux/atomic.h>
#include <linux/eventfd.h>
#include "tlkm_logging.h"
#include "tlkm_control.h"
#include "pcie/pcie.h"
#include "pcie/pcie_irq.h"
#include "pcie/pcie_device.h"
#include "pcie/pcie_qdma.h"
#include "common/eventfd_compat.h"

int pcie_irqs_init(struct tlkm_device *dev, struct list_head *interrupts)
{
	struct tlkm_pcie_device *pdev =
		(struct tlkm_pcie_device *)dev->private_data;

	// The INTC0 offset comes from the bitstream controlled status core;
	// reject it unless the whole register is inside the platform space.
	dev_addr_t intc0 = tlkm_status_get_component_base(
		dev, "PLATFORM_COMPONENT_INTC0");

	pdev->ack_register = NULL;
	if (intc0 != (dev_addr_t)-1) {
		if (intc0 > dev->plat.size ||
		    dev->plat.size - intc0 < 0x8124) {
			DEVERR(dev->dev_id,
			       "INTC0 component at 0x%llx is outside the platform register space",
			       (unsigned long long)intc0);
			return -EINVAL;
		}
		pdev->ack_register =
			(volatile uint32_t *)(dev->mmap.plat + intc0 + 0x8120);
	}

	// set GIER of QDMA interrupt controller
	if (pcie_is_qdma_in_use(dev)) {
		if (intc0 == (dev_addr_t)-1) {
			DEVERR(dev->dev_id,
			       "QDMA in use but the status core has no INTC0 component");
			return -EINVAL;
		}
		iowrite32(1, dev->mmap.plat + intc0 + 0x8104);
	}
	return 0;
}

void pcie_irqs_exit(struct tlkm_device *dev)
{
	dev_addr_t intc0 = tlkm_status_get_component_base(
		dev, "PLATFORM_COMPONENT_INTC0");

	// reset GIER of QDMA interrupt controller
	if (pcie_is_qdma_in_use(dev) && intc0 != (dev_addr_t)-1 &&
	    intc0 <= dev->plat.size && dev->plat.size - intc0 >= 0x8108)
		iowrite32(0, dev->mmap.plat + intc0 + 0x8104);
}

irqreturn_t intr_handler_platform(int irq, void *data)
{
	struct tlkm_irq_mapping *mapping = (struct tlkm_irq_mapping *)data;
	struct tlkm_pcie_device *dev = mapping->dev->private_data;
	if (mapping->eventfd != 0) {
		compat_eventfd_signal(mapping->eventfd, 1);
	}
	if (dev->ack_register)
		dev->ack_register[0] = mapping->irq_no;
	return IRQ_HANDLED;
}

int pcie_irqs_request_platform_irq(struct tlkm_device *dev,
				   struct tlkm_irq_mapping *mapping)
{
	int err = 0;
	struct tlkm_pcie_device *pdev =
		(struct tlkm_pcie_device *)dev->private_data;

	DEVLOG(dev->dev_id, TLKM_LF_IRQ, "requesting platform irq #%d",
	       mapping->irq_no);

	if (mapping->irq_no == QDMA_IRQ_VEC_H2C && pcie_is_qdma_in_use(dev)) {
		err = request_irq(pci_irq_vector(pdev->pdev,
						 QDMA_IRQ_VEC_H2C),
				  qdma_intr_handler_write, IRQF_EARLY_RESUME,
				  TLKM_PCI_NAME, (void *)mapping);
		if (err) {
			DEVERR(dev->dev_id,
			       "could not request QDMA H2C interrupt: %d",
			       err);
			return err;
		}
	} else if (mapping->irq_no == QDMA_IRQ_VEC_C2H && pcie_is_qdma_in_use(dev)) {
		err = request_irq(pci_irq_vector(pdev->pdev,
						 QDMA_IRQ_VEC_C2H),
				  qdma_intr_handler_read, IRQF_EARLY_RESUME,
				  TLKM_PCI_NAME, (void *)mapping);
		if (err) {
			DEVERR(dev->dev_id,
				"could not request QDMA C2H interrupt: %d",
				err);
			return err;
		}
	} else if (mapping->irq_no == QDMA_IRQ_VEC_C2H_ST && pcie_is_qdma_in_use(dev)) {
		err = request_irq(pci_irq_vector(pdev->pdev, QDMA_IRQ_VEC_C2H_ST), qdma_intr_handler_c2h_stream, IRQF_EARLY_RESUME, TLKM_PCI_NAME, (void *)mapping);
		if (err) {
			DEVERR(dev->dev_id, "could not request QDMA C2H Stream interrupt: %d", err);
			return err;
		}
	} else if (mapping->irq_no == QDMA_IRQ_VEC_H2C_ST && pcie_is_qdma_in_use(dev)) {
		err = request_irq(pci_irq_vector(pdev->pdev, QDMA_IRQ_VEC_H2C_ST), qdma_intr_handler_h2c_stream, IRQF_EARLY_RESUME, TLKM_PCI_NAME, (void *)mapping);
		if (err) {
			DEVERR(dev->dev_id, "could not request QDMA H2C Stream interrupt: %d", err);
			return err;
		}
	} else {
		if ((err = request_irq(pci_irq_vector(pdev->pdev,
						      mapping->irq_no),
				       intr_handler_platform, IRQF_EARLY_RESUME,
				       TLKM_PCI_NAME, (void *)mapping))) {
			DEVERR(dev->dev_id,
			       "could not request interrupt #%d: %d",
			       mapping->irq_no, err);
			return err;
		}
	}

	DEVLOG(dev->dev_id, TLKM_LF_IRQ,
	       "interrupt line %d/%d assigned with return value %d",
	       mapping->irq_no, pci_irq_vector(pdev->pdev, mapping->irq_no),
	       err);
	return err;
}

void pcie_irqs_release_platform_irq(struct tlkm_device *dev,
				    struct tlkm_irq_mapping *mapping)
{
	struct tlkm_pcie_device *pdev =
		(struct tlkm_pcie_device *)dev->private_data;

	DEVLOG(dev->dev_id, TLKM_LF_IRQ, "freeing interrupt #%d",
	       mapping->irq_no);
	free_irq(pci_irq_vector(pdev->pdev, mapping->irq_no), (void *)mapping);
}
