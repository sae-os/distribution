# Connection details come from the local environment. See docs/polaris.md.
.PHONY: lab-build lab-deploy lab-run lab-status lab-stop lab-serial
lab-build: $(if $(filter polaris10,$(LAB_FIRMWARE)),polaris-iso,iso)
lab-deploy lab-run: lab-build
	python3 scripts/lab.py $(@:lab-%=%) $(if $(filter polaris10,$(LAB_FIRMWARE)),target/polaris/saeos.iso,$(ISO_IMAGE))
lab-status lab-stop lab-serial:
	python3 scripts/lab.py $(@:lab-%=%)
